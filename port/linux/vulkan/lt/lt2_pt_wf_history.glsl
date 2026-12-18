// LT2_PT_WF_HISTORY.GLSL
//
// Wavefront path tracer history & secondary-evaluation module (4/4): ReSTIR GI & Glossy
// reservoir packing, target & shift-Jacobian helpers, temporal surface matching,
// Unified ReSTIR-DI evaluation & visibility (WF_NEED_UNIFIED_DI), SHaRC radiance hash
// cache accumulation (WF_USE_SHARC), and secondary hit shading (WF_NEED_SECONDARY_SHADE).
// Depends on lt2_pt_wf_lights.glsl (and transitively brdf + layout).

#ifndef LT2_PT_WF_HISTORY_GLSL
#define LT2_PT_WF_HISTORY_GLSL

#include "lt2_pt_wf_lights.glsl"

// ---------- Compact ReSTIR GI & Glossy sample & reservoir packing (24 B/px: 16 B POS + 8 B RAD)
// POS (RGBA32_UINT):
//   xyz: floatBitsToUint(x_s_or_dir) (full FP32 precision)
//   w:   bits  0..1  = kind (0 = invalid, 1 = surface hit, 2 = distant sky dir)
//        bit   2     = eligible (0 or 1)
//        bits  3..7  = M (0..31)
//        bits  8..15 = glossy normal residual or GI carry, age and change
//        bits 16..31 = wf_pack_bump16(n_s) (8+8 snorm octahedral normal)
// GI RAD (RG32_UINT for both the initial sample and temporal history):
//   x: wf_pack_rgb9e5(L_o) (shared-exponent HDR RGB9E5)
//   y: floatBitsToUint(W) (full FP32 weight, zero for initial samples)
// Directional glossy RAD keeps the two components separate. Initially both
// are incident RGB9E5. History stores W * L_diffuse and the already shaded
// local reflection. Only the first component can be reconnected.
#define WF_RES_KIND_NONE    0u
#define WF_RES_KIND_SURFACE 1u
#define WF_RES_KIND_SKY     2u
#define WF_RES_ELIGIBLE_BIT 4u
// Mark reprojected winners for visibility validation. Glossy M fits
// in four bits. GI needs five, but has no normal residual.
#define WF_GI_CARRIED 256u
#define WF_SPEC_CARRIED 128u

uvec4 wf_res_pack_pos(vec4 pos, vec3 n_s, uint M, float roughness, bool eligible)
{
    uint kind = (pos.w > 0.0) ? WF_RES_KIND_SURFACE : ((pos.w < 0.0) ? WF_RES_KIND_SKY : WF_RES_KIND_NONE);
    uvec3 xyz = uvec3(0u);
    if (kind != WF_RES_KIND_NONE)
    {
        if (any(isnan(pos.xyz)) || any(isinf(pos.xyz)))
            kind = WF_RES_KIND_NONE;
        else
            xyz = floatBitsToUint(pos.xyz);
    }
    uint r8 = uint(clamp(round(roughness * 255.0), 0.0, 255.0));
    uint meta = kind
        | (eligible ? WF_RES_ELIGIBLE_BIT : 0u)
        | (min(M, 31u) << 3u)
        | (r8 << 8u)
        | (wf_pack_bump16(n_s) << 16u);
    return uvec4(xyz, meta);
}

void wf_res_unpack_pos(uvec4 raw, out vec4 pos, out vec3 n_s, out uint M, out float roughness, out bool eligible)
{
    uint meta = raw.w;
    uint kind = meta & 3u;
    float w = (kind == WF_RES_KIND_SURFACE) ? 1.0 : ((kind == WF_RES_KIND_SKY) ? -1.0 : 0.0);
    pos = vec4(uintBitsToFloat(raw.xyz), w);
    eligible = (meta & WF_RES_ELIGIBLE_BIT) != 0u;
    M = (meta >> 3u) & 31u;
    roughness = float((meta >> 8u) & 0xFFu) * (1.0 / 255.0);
    n_s = wf_unpack_bump16(meta >> 16u);
}

uvec4 wf_res_pack_rad(vec3 L_o, float W)
{
    float w_clean = (isnan(W) || isinf(W) || !(W > 0.0)) ? 0.0 : W;
    return uvec4(wf_pack_rgb9e5(L_o), floatBitsToUint(w_clean), 0u, 0u);
}

void wf_res_unpack_rad(uvec2 raw, out vec3 L_o, out float W)
{
    L_o = wf_unpack_rgb9e5(raw.x);
    W = uintBitsToFloat(raw.y);
    if (isnan(W) || isinf(W) || !(W > 0.0))
        W = 0.0;
}

vec3 wf_gi_clamp_radiance(vec3 L_o, float max_lum)
{
    if (any(isnan(L_o)) || any(isinf(L_o)))
        return vec3(0.0);
    L_o = max(L_o, vec3(0.0));
    float lum = wf_luminance(L_o);
    if (lum > max_lum)
        L_o *= max_lum / lum;
    return L_o;
}

// Single-image 16 B/px ReSTIR GI / Path-Space ReSTIR PT reservoir (RGBA32_UINT):
//   x: packHalf2x16(rel.xy) where rel = (kind == SKY) ? dir : (x_s - origin_p)
//   y: bits  0..15 = packHalf2x16(rel.z)
//      bits 16..31 = 16-bit Path-Space ReSTIR PT x2 descriptor (zero extra VRAM, 0 = legacy/diffuse):
//                    bit  0     = WF_PT_META_VALID (1 = packed by ReSTIR PT)
//                    bit  1     = WF_PT_META_GLOSSY_X2 (x2 has smooth glossy lobe)
//                    bit  2     = WF_PT_META_SPEC_CHAIN (Lo2 includes Wave 17A bounce-2 specular chain)
//                    bit  3     = WF_PT_META_MULTIBOUNCE (Lo2 includes bounce-2 radiance)
//                    bits 4..11 = quantized 8-bit x2 roughness (0..255)
//   z: wf_pack_weighted_radiance(L_o, W) (scale-invariant L*W with full FP32 exponent)
//   w: meta (kind:2, eligible:1, M:5, carry/confidence:8, n_s:16)
#define WF_PT_META_VALID       1u
#define WF_PT_META_GLOSSY_X2   2u
#define WF_PT_META_SPEC_CHAIN  4u
#define WF_PT_META_MULTIBOUNCE 8u

uint wf_pt_pack_meta(float x2_rough, bool glossy_x2, bool spec_chain, bool multibounce)
{
    uint r8 = uint(clamp(round(x2_rough * 255.0), 0.0, 255.0));
    return WF_PT_META_VALID
        | (glossy_x2 ? WF_PT_META_GLOSSY_X2 : 0u)
        | (spec_chain ? WF_PT_META_SPEC_CHAIN : 0u)
        | (multibounce ? WF_PT_META_MULTIBOUNCE : 0u)
        | (r8 << 4u);
}

float wf_pt_meta_roughness(uint pt_meta)
{
    if ((pt_meta & WF_PT_META_VALID) == 0u)
        return 1.0;
    return float((pt_meta >> 4u) & 0xFFu) * (1.0 / 255.0);
}

uint wf_gi_unpack_meta(uvec4 raw)
{
    return raw.y >> 16u;
}

uvec4 wf_gi_pack_pt(vec3 origin_p, vec4 pos, vec3 n_s, uint M, bool eligible, vec3 L_o, float W, uint pt_meta)
{
    uint kind = (pos.w > 0.0) ? WF_RES_KIND_SURFACE : ((pos.w < 0.0) ? WF_RES_KIND_SKY : WF_RES_KIND_NONE);
    uint xy = 0u, z0 = 0u, rad_w = 0u;
    if (kind != WF_RES_KIND_NONE)
    {
        vec3 rel = (kind == WF_RES_KIND_SURFACE) ? (pos.xyz - origin_p) : pos.xyz;
        if (any(isnan(rel)) || any(isinf(rel)))
            kind = WF_RES_KIND_NONE;
        else
        {
            rel = clamp(rel, vec3(-65504.0), vec3(65504.0));
            xy = packHalf2x16(rel.xy);
            z0 = (packHalf2x16(vec2(rel.z, 0.0)) & 0xFFFFu) | ((pt_meta & 0xFFFFu) << 16u);
            rad_w = wf_pack_weighted_radiance(L_o, W);
        }
    }
    uint meta = kind
        | (eligible ? WF_RES_ELIGIBLE_BIT : 0u)
        | (min(M, 31u) << 3u)
        | (wf_pack_bump16(n_s) << 16u);
    return uvec4(xy, z0, rad_w, meta);
}

uvec4 wf_gi_pack(vec3 origin_p, vec4 pos, vec3 n_s, uint M, bool eligible, vec3 L_o, float W)
{
    return wf_gi_pack_pt(origin_p, pos, n_s, M, eligible, L_o, W, 0u);
}

void wf_gi_unpack(uvec4 raw, vec3 origin_p, out vec4 pos, out vec3 n_s, out uint M, out bool eligible,
    out vec3 L_o, out float W)
{
    uint meta = raw.w;
    uint kind = meta & 3u;
    float w = (kind == WF_RES_KIND_SURFACE) ? 1.0 : ((kind == WF_RES_KIND_SKY) ? -1.0 : 0.0);
    vec3 rel = vec3(unpackHalf2x16(raw.x), unpackHalf2x16(raw.y & 0xFFFFu).x);
    pos = vec4((kind == WF_RES_KIND_SURFACE) ? (origin_p + rel) : rel, w);
    eligible = (meta & WF_RES_ELIGIBLE_BIT) != 0u;
    M = (meta >> 3u) & 31u;
    n_s = wf_unpack_bump16(meta >> 16u);
    wf_unpack_weighted_radiance(raw.z, L_o, W);
}

void wf_gi_store_init_pt(ivec2 pixel, vec3 rel_or_dir, float signed_t, vec3 L_o, vec3 n_s, uint pt_meta)
{
    float cap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 6.0 : 24.0;
    vec3 c = wf_gi_clamp_radiance(L_o, cap);
    imageStore(lt2_uint_out[WF_IMG_GI_INIT_POS], wf_res_coord(pixel),
        wf_gi_pack_pt(vec3(0.0), vec4(rel_or_dir, signed_t), n_s, 1u, true, c, 1.0, pt_meta));
}

void wf_gi_store_init(ivec2 pixel, vec3 rel_or_dir, float signed_t, vec3 L_o, vec3 n_s)
{
    wf_gi_store_init_pt(pixel, rel_or_dir, signed_t, L_o, n_s, 0u);
}

vec3 wf_prev_pixel_ray(ivec2 prev, uint owner)
{
    vec2 low = vec2(pass.previous_corners.xy), sz = vec2(pass.previous_corners.zw) - low;
    vec2 screen = (vec2(prev) + 0.5 - low) * 2.0 / sz - 1.0;
    float t = lt2_first_person(owner) && pass.previous[2].w > 0.0 ? pass.previous[2].w : 1.0;
    return normalize(camera_ray(pass.previous[1].xyz, pass.previous[2].xyz, pass.previous[3].xyz, screen, t));
}

// Target function p_hat(x_v, n_v, r) = luminance(L_o) * max(dot(n_v, wi), 0), rejecting backfaces.
float wf_gi_target(vec3 x_v, vec3 n_v, vec3 face_v, vec4 pos, vec3 n_s, vec3 L_o, out vec3 wi)
{
    wi = vec3(0.0);
    if (pos.w == 0.0)
        return 0.0;
    if (pos.w < 0.0)
    {
        float l2 = dot(pos.xyz, pos.xyz);
        if (!(l2 > 1.0e-8))
            return 0.0;
        wi = pos.xyz * inversesqrt(l2);
    }
    else
    {
        vec3 to = pos.xyz - x_v;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-6))
            return 0.0;
        wi = to * inversesqrt(d2);
        if (!(dot(n_s, -wi) > 1.0e-3))
            return 0.0;
    }
    if (dot(face_v, wi) <= 0.0)
        return 0.0;
    float cos_v = dot(n_v, wi);
    if (!(cos_v > 0.0))
        return 0.0;
    return wf_luminance(L_o) * cos_v;
}

// Ouyang et al. 2021 Eq. 11 shift Jacobian |d omega_dst / d omega_src| for shifting
// sample (pos, n_s) from shading point x_src to x_dst:
//   J_{src -> dst} = (cos_phi_dst / cos_phi_src) * (d_src^2 / d_dst^2)
// Forward and reverse MIS must use reciprocal densities. Reject an
// ill-conditioned pair in both directions instead of clipping either ratio.
float wf_reconnect_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s, float limit)
{
    if (pos.w == 0.0)
        return 0.0;
    if (pos.w < 0.0)
        return 1.0;
    vec3 to_src = pos.xyz - x_src;
    vec3 to_dst = pos.xyz - x_dst;
    float d_src2 = dot(to_src, to_src);
    float d_dst2 = dot(to_dst, to_dst);
    // Reject ultra-close floor-to-wall crease hits (min(d_src, d_dst) < 0.04) symmetrically.
    if (!(d_src2 >= 1.6e-3) || !(d_dst2 >= 1.6e-3))
        return 0.0;
    float cos_src = dot(n_s, -to_src * inversesqrt(d_src2));
    float cos_dst = dot(n_s, -to_dst * inversesqrt(d_dst2));
    if (!(cos_src > 1.0e-3) || !(cos_dst > 1.0e-3))
        return 0.0;
    float a = cos_dst * d_src2;
    float b = cos_src * d_dst2;
    return max(a, b) <= limit * min(a, b) ? a / b : 0.0;
}

float wf_gi_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s)
{
    return wf_reconnect_jacobian(x_src, x_dst, pos, n_s, 4.0);
}

// Wave 18B: Path-Space ReSTIR PT (Lin et al. SIGGRAPH 2022) reconnection target, Jacobian & lobe gate.
// Evaluates full receiver Fresnel-modulated diffuse BSDF along the reconnected direction wi.
float wf_pt_gi_target(PtVertex v, vec4 pos, vec3 n_s, vec3 L_o, out vec3 wi)
{
    wi = vec3(0.0);
    if (pos.w == 0.0)
        return 0.0;
    if (pos.w < 0.0)
    {
        float l2 = dot(pos.xyz, pos.xyz);
        if (!(l2 > 1.0e-8))
            return 0.0;
        wi = pos.xyz * inversesqrt(l2);
    }
    else
    {
        vec3 to = pos.xyz - v.p;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-6))
            return 0.0;
        wi = to * inversesqrt(d2);
        if (!(dot(n_s, -wi) > 1.0e-3))
            return 0.0;
    }
    if (dot(v.face, wi) <= 0.0)
        return 0.0;
    float cos_v = dot(v.n, wi);
    if (!(cos_v > 0.0))
        return 0.0;
    float t = wf_luminance(L_o * pt_diffuse_share(v, wi)) * cos_v;
    return (isnan(t) || isinf(t) || !(t > 0.0)) ? 0.0 : t;
}

// Exact area-to-solid-angle reconnection Jacobian |J_{src->dst}| = (cos(theta_2_dst) / cos(theta_2_src)) *
// (dist_src^2 / dist_dst^2), symmetrically rejecting near-vertex (<5 cm), grazing (cos <= 0.05),
// extreme-ratio (outside [1/limit, limit] within [0.1, 10.0]), and view-dependent glossy/spec-chain
// x2 angle shifts so J_{src->dst} * J_{dst->src} == 1.0 identically in pairwise MIS (zero bias).
float wf_pt_reconnect_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s, uint pt_meta, float limit)
{
    if (pos.w == 0.0)
        return 0.0;
    if (pos.w < 0.0)
        return 1.0;
    vec3 to_src = pos.xyz - x_src;
    vec3 to_dst = pos.xyz - x_dst;
    float d_src2 = dot(to_src, to_src);
    float d_dst2 = dot(to_dst, to_dst);
    if (!(d_src2 >= 2.5e-3) || !(d_dst2 >= 2.5e-3) || isinf(d_src2) || isinf(d_dst2))
        return 0.0;
    vec3 wo_src = -to_src * inversesqrt(d_src2);
    vec3 wo_dst = -to_dst * inversesqrt(d_dst2);
    float cos_src = dot(n_s, wo_src);
    float cos_dst = dot(n_s, wo_dst);
    if (!(cos_src > 0.05) || !(cos_dst > 0.05))
        return 0.0;
    if ((pt_meta & (WF_PT_META_GLOSSY_X2 | WF_PT_META_SPEC_CHAIN)) != 0u)
    {
        float r2 = wf_pt_meta_roughness(pt_meta);
        float cos_min = (pt_meta & WF_PT_META_SPEC_CHAIN) != 0u
            ? mix(0.992, 0.84, clamp(r2 * 4.0, 0.0, 1.0))
            : mix(0.975, 0.72, clamp(r2 * 2.85, 0.0, 1.0));
        if (dot(wo_src, wo_dst) < cos_min)
            return 0.0;
    }
    float a = cos_dst * d_src2;
    float b = cos_src * d_dst2;
    if (!(a > 0.0) || !(b > 0.0) || max(a, b) > limit * min(a, b))
        return 0.0;
    float J = a / b;
    return (isnan(J) || isinf(J)) ? 0.0 : J;
}

float wf_pt_gi_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s, uint pt_meta)
{
    return wf_pt_reconnect_jacobian(x_src, x_dst, pos, n_s, pt_meta, 8.0);
}

float wf_pt_spec_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s)
{
    return wf_pt_reconnect_jacobian(x_src, x_dst, pos, n_s, 0u, 4.0);
}

// Symmetric receiver BSDF lobe-compatibility predicate: prevents reconnecting sharp mirror/visor
// reflections onto rough diffuse walls or mismatched GGX roughness bands.
bool wf_pt_lobe_compatible(uvec4 surf0, float rough0, uvec4 surf1, float rough1, bool glossy_pass)
{
    bool g0 = (surf0.y & 0x40u) != 0u;
    bool g1 = (surf1.y & 0x40u) != 0u;
    if (glossy_pass)
    {
        if (g0 != g1)
            return false;
        float r_tol = clamp(0.35 * min(rough0, rough1), 0.04, 0.18);
        return abs(rough0 - rough1) <= r_tol;
    }
    bool sharp0 = g0 && rough0 < 0.18;
    bool sharp1 = g1 && rough1 < 0.18;
    if (sharp0 != sharp1)
        return false;
    if (g0 != g1 && abs(rough0 - rough1) > 0.45)
        return false;
    return true;
}

// ---------- ReSTIR Glossy sample store + exact GGX target/VNDF/Jacobian helpers
void wf_spec_unpack_history(uvec2 raw, out vec3 L, out float W)
{
#if WF_DIRECTIONAL
    wf_unpack_weighted_radiance(raw.x, L, W);
#else
    wf_res_unpack_rad(raw, L, W);
#endif
}

// Share the existing incident-radiance limit between the two lobes. Their
// sum at the sampled view must equal the original unsplit estimate.
void wf_spec_split(vec3 total, vec3 diffuse, float cap, out vec3 reusable, out vec3 local)
{
    float lum = wf_luminance(total);
    float scale = lum > cap ? cap / lum : 1.0;
    reusable = min(total, diffuse) * scale;
    local = total * scale - reusable;
}

void wf_spec_store_init(ivec2 pixel, vec3 x_s_or_dir, float signed_t, vec3 L_o, vec3 n_s)
{
    float cap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 8.0 : 32.0;
    vec3 c = wf_gi_clamp_radiance(L_o, cap);
    ivec2 rc = wf_res_coord(pixel);
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc,
        wf_res_pack_pos(vec4(x_s_or_dir, signed_t), n_s, 1u, 0.0, true));
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_RAD], rc, uvec4(wf_pack_rgb9e5(c), 0u, 0u, 0u));
}

// Pi-scaled GGX VNDF source PDF matching pt_specular()'s E/pi convention:
//   p_vndf_pi(v, wi) = pi * D(h) * G1(v) / (4 * nv) = alpha^2 / (2 * den^2 * (nv + sv))
// Uses the same max(v.roughness, 0.10) floor as di_shade.comp's spec_eligible VNDF draw,
// wf_spec_target(), and lt2_pt_wf_reuse.comp's final shading so low-roughness GGX peaks
// never mismatch or explode.
float wf_spec_vndf_pdf_pi(PtVertex v, vec3 wi)
{
    float nv = max(dot(v.n, v.v), 0.0);
    float nl = max(dot(v.n, wi), 0.0);
    if (nv <= 1.0e-5 || nl <= 1.0e-5)
        return 0.0;
    vec3 h_sum = v.v + wi;
    float hl2 = dot(h_sum, h_sum);
    if (!(hl2 > 1.0e-12))
        return 0.0;
    vec3 h = h_sum * inversesqrt(hl2);
    float nh = max(dot(v.n, h), 0.0);
    float r_eff = max(v.roughness, 0.10);
    float alpha = max(r_eff * r_eff, 0.001);
    float alpha2 = alpha * alpha;
    float den = (1.0 - nh * nh) + nh * nh * alpha2;
    float sv = pt_smith(nv, alpha2);
    return alpha2 / max(2.0 * den * den * (nv + sv), 1.0e-14);
}

// Both parts of a fresh glossy sample use this receiver response and
// the same VNDF proposal, even if only one part carries light.
vec3 wf_spec_response(PtVertex v, vec4 pos, vec3 n_s, out vec3 wi)
{
    wi = vec3(0.0);
    if (pos.w == 0.0)
        return vec3(0.0);
    if (pos.w < 0.0)
    {
        float l2 = dot(pos.xyz, pos.xyz);
        if (!(l2 > 1.0e-8))
            return vec3(0.0);
        wi = pos.xyz * inversesqrt(l2);
    }
    else
    {
        vec3 to = pos.xyz - v.p;
        float d2 = dot(to, to);
        if (!(d2 > 1.0e-6))
            return vec3(0.0);
        wi = to * inversesqrt(d2);
        if (!(dot(n_s, -wi) > 1.0e-3))
            return vec3(0.0);
    }
    if (dot(v.face, wi) <= 0.0)
        return vec3(0.0);
    float cos_v = dot(v.n, wi);
    if (!(cos_v > 0.0))
        return vec3(0.0);
    PtVertex vs = v;
    vs.roughness = max(v.roughness, 0.10);
    return pt_specular(vs, wi) * cos_v;
}

float wf_spec_target(PtVertex v, vec4 pos, vec3 n_s, vec3 L_o, out vec3 wi)
{
    return wf_luminance(L_o * wf_spec_response(v, pos, n_s, wi));
}

float wf_spec_jacobian(vec3 x_src, vec3 x_dst, vec4 pos, vec3 n_s)
{
    return wf_reconnect_jacobian(x_src, x_dst, pos, n_s, 2.5);
}

uvec4 wf_surf_pack(uvec4 words, uvec4 guide, PtVertex v)
{
    bool glossy_s = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
    bool mirror_s = glossy_s && all(equal(min(v.f0, v.f90), vec3(1.0)));
    bool spec_el = glossy_s && !mirror_s &&
        !wf_is_rough_spec_fold(v, glossy_s, mirror_s, lt2_first_person(v.owner)) && v.roughness >= 0.045;
    bool has_mat = (v.owner != 0u) || glossy_s || v.foliage;
    uint mat_tag = ((guide.z ^ (guide.z >> 7u)) & 0x1Fu) |
        (has_mat ? WF_SURF_FLAG_HAS_MAT : 0u) | (spec_el ? 0x40u : 0u);
    uint rough8 = uint(clamp(round(v.roughness * 255.0), 0.0, 255.0));
    uint two_sided = (words.y & LT2_INPUT_CARDS) != 0u ? 0x8000u : 0u;
    return uvec4(words.x,
        mat_tag | (rough8 << 7u) | two_sided | (wf_pack_bump16(v.n) << 16u),
        words.z, words.w);
}

// The surface already stores roughness. In glossy history use that duplicate
// byte for two four-bit residuals around the surface's oct8 shading normal.
// At roughness 0.1 the oct8 error can be as wide as the GGX lobe itself,
// changing the source target by orders of magnitude during pairwise MIS.
uvec4 wf_spec_pack_pos(vec4 pos, vec3 ns, uint M, uvec4 surf, vec3 n)
{
    vec2 base = unpackSnorm4x8(surf.y >> 16u).xy;
    vec2 error = (wf_oct_encode(n) - base) * 127.0;
    uvec2 fine = uvec2(clamp(floor(error * 16.0 + 8.5), 0.0, 15.0));
    uvec4 raw = wf_res_pack_pos(pos, ns, M, 0.0, true);
    raw.w |= (fine.x << 8u) | (fine.y << 12u);
    return raw;
}

void wf_spec_unpack_pos(uvec4 raw, out vec4 pos, out vec3 ns, out uint M, out bool eligible)
{
    float unused;
    raw.w &= ~WF_SPEC_CARRIED;
    wf_res_unpack_pos(raw, pos, ns, M, unused, eligible);
}

vec3 wf_spec_source_normal(uvec4 surf, uint meta)
{
    vec2 base = unpackSnorm4x8(surf.y >> 16u).xy;
    vec2 fine = vec2(uvec2(meta >> 8u, meta >> 12u) & 15u);
    return lt2_unfold(clamp(base + (fine - 8.0) / (16.0 * 127.0), -1.0, 1.0));
}

// A frame without a fresh glossy draw has no competing proposal to bound
// the reconnection weight. Only carry a path between overlapping lobes.
bool wf_spec_overlap(PtVertex v, vec3 source_n, vec3 source_v, float source_r)
{
    float r = max(min(v.roughness, source_r), 0.10);
    vec3 shift = reflect(-v.v, v.n) - reflect(-source_v, source_n);
    // Roughness-scaled lobe overlap + bump-shift floor absorbs oct8 quantization
    // and 2-px half-res camera motion across bumped metal (r=0.14..0.28).
    float tol = 4.0 * r * r * r * r + 2.5 * r * r + 0.18;
    return dot(shift, shift) <= tol;
}

bool wf_di_surf_match(uvec4 curr, uvec4 other, float expected_depth, float rough0)
{
    float other_depth = uintBitsToFloat(other.z);
    if (!(other_depth > 0.0) || isinf(other_depth) || isnan(other_depth))
        return false;
    if (curr.w != other.w || (curr.y & 0x7Fu) != (other.y & 0x7Fu))
        return false;
    if (curr.w == 0u)
    {
        if (abs(other_depth - expected_depth) > 0.05 * max(expected_depth, 0.001))
            return false;
    }
    else
    {
        float curr_depth = uintBitsToFloat(curr.z);
        if (min(abs(other_depth - expected_depth), abs(other_depth - curr_depth)) >
            max(0.05 * max(expected_depth, curr_depth), 0.04))
            return false;
    }
    vec3 n0 = lt2_unfold(unpackSnorm2x16(curr.x));
    vec3 n1 = lt2_unfold(unpackSnorm2x16(other.x));
    if (!(dot(n0, n1) > 0.9))
        return false;
    vec3 nb0 = lt2_unfold(unpackSnorm4x8(curr.y >> 16u).xy);
    vec3 nb1 = lt2_unfold(unpackSnorm4x8(other.y >> 16u).xy);
    // Gate ReSTIR-DI domain matching on geometric face normal + depth, with only a loose
    // hemisphere sanity check on per-texel bump normals so subpixel jitter on bump-mapped
    // Forerunner walls doesn't reset M to 1 every frame (p_hat evaluates the exact bump normal).
    return dot(nb0, nb1) >= (rough0 < 0.12 ? 0.55 : 0.35);
}

// Wave 65: 2D half-res previous-surface lookup for 2x2 rotating-quad DI.
// Reads ONLY L2-hot WF_IMG_HALF_SURF_PREV (33 MB vs 132 MB DI_SURF_PREV) with
// 2D silhouette fallback (horizontal, vertical, diagonal) on edge pixels.
bool wf_quad_prev_surf(uvec4 curr_surf, ivec2 prev_full, float exp_d, float curr_rough,
    uint prev_frame_idx, out ivec2 out_px, out ivec2 out_half, out uvec4 out_surf)
{
    ivec2 rect_xy = pass.rectangle.xy;
    ivec2 rect_max = pass.rectangle.zw - 1;
    ivec2 half_max = max(((pass.rectangle.zw - rect_xy + 1) >> 1) - 1, ivec2(0));
    ivec2 prev_off = wf_quad_offset(prev_frame_idx);
    ivec2 h0 = clamp((prev_full - rect_xy) >> 1, ivec2(0), half_max);
    ivec2 pa0 = min(rect_xy + (h0 << 1) + prev_off, rect_max);
    uvec4 s0 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h0);
    if (s0.z != 0u && wf_di_surf_match(curr_surf, s0, exp_d, curr_rough))
    {
        out_px = pa0;
        out_half = h0;
        out_surf = s0;
        return true;
    }
    ivec2 d = clamp(prev_full - pa0, ivec2(-1), ivec2(1));
    if (d.x != 0)
    {
        ivec2 h1 = h0 + ivec2(d.x, 0);
        if (h1.x >= 0 && h1.x <= half_max.x)
        {
            uvec4 s1 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h1);
            if (s1.z != 0u && wf_di_surf_match(curr_surf, s1, exp_d, curr_rough))
            {
                out_px = min(rect_xy + (h1 << 1) + prev_off, rect_max);
                out_half = h1;
                out_surf = s1;
                return true;
            }
        }
    }
    if (d.y != 0)
    {
        ivec2 h2 = h0 + ivec2(0, d.y);
        if (h2.y >= 0 && h2.y <= half_max.y)
        {
            uvec4 s2 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h2);
            if (s2.z != 0u && wf_di_surf_match(curr_surf, s2, exp_d, curr_rough))
            {
                out_px = min(rect_xy + (h2 << 1) + prev_off, rect_max);
                out_half = h2;
                out_surf = s2;
                return true;
            }
        }
    }
    if (d.x != 0 && d.y != 0)
    {
        ivec2 h3 = h0 + d;
        if (h3.x >= 0 && h3.x <= half_max.x && h3.y >= 0 && h3.y <= half_max.y)
        {
            uvec4 s3 = lt2_fetch_uint(WF_IMG_HALF_SURF_PREV, h3);
            if (s3.z != 0u && wf_di_surf_match(curr_surf, s3, exp_d, curr_rough))
            {
                out_px = min(rect_xy + (h3 << 1) + prev_off, rect_max);
                out_half = h3;
                out_surf = s3;
                return true;
            }
        }
    }
    out_px = pa0;
    out_half = h0;
    out_surf = s0;
    return false;
}

bool wf_spec_capture(uint flags, float spread)
{
    uint mask = WF_RAY_FLAG_SPECULAR | WF_RAY_FLAG_FIRST_GLOSSY | WF_RAY_FLAG_DELTA;
    return (own.seed.w & WF_FLAG_RESTIR_SPEC) != 0u &&
        (flags & mask) == (WF_RAY_FLAG_SPECULAR | WF_RAY_FLAG_FIRST_GLOSSY) && spread >= 0.002025;
}

// A glossy SHaRC hit completes the position left by trace. Reuse the ray fields
// already loaded by shade, including the original weight before FP16 clamping.
void wf_cached_result(uint ray_idx, vec3 rgb, bool spec_capture, uint flags, vec3 weight)
{
    if (!spec_capture)
    {
        wf_result_add(ray_idx, rgb);
        return;
    }
    if (any(isnan(rgb)) || any(isinf(rgb)))
        return;
    vec3 lo = vec3(
        weight.r > 1.0e-5 ? rgb.r / weight.r : 0.0,
        weight.g > 1.0e-5 ? rgb.g / weight.g : 0.0,
        weight.b > 1.0e-5 ? rgb.b / weight.b : 0.0);
    ivec2 ray_pixel = ivec2(int(flags & 0x3FFFu), int((flags >> 14u) & 0x3FFFu));
    ivec2 rc = wf_res_coord(ray_pixel);
    uvec4 pre_pos = lt2_fetch_uint(WF_IMG_SPEC_INIT_POS, rc);
    pre_pos.w = (pre_pos.w & 0xFFFF0003u) | WF_RES_ELIGIBLE_BIT | (1u << 3u);
    float cap = (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 8.0 : 32.0;
    vec3 c = wf_gi_clamp_radiance(lo, cap);
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc, pre_pos);
    imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_RAD], rc, uvec4(wf_pack_rgb9e5(c), 0u, 0u, 0u));
}

// ---------- Unified ReSTIR DI (static lamps + changing/combat lights + suns in one reservoir)
#ifdef WF_NEED_UNIFIED_DI
#ifndef WF_EMITTER_OBJECT
#define WF_EMITTER_OBJECT 0x80000000u
#endif
#define WF_UEV_FLAG_ALLOW_SPEC    1u
#define WF_UEV_FLAG_TRANSIENT     2u
#define WF_UEV_FLAG_BACK_FOLIAGE  4u
#define WF_UEV_FLAG_FP_SELF       8u
#define WF_UEV_FLAG_STILL_LAMP    16u

struct WfUnifiedEval
{
    vec3 e;          // unshadowed E / pi at v.p (identical units across all 3 light classes)
    vec3 l_dir;      // unit direction from v.p toward emitter
    vec3 y_or_dir;   // world point y (STATIC/CHANGING) or unit ray direction (SUN)
    float target;    // RIS target p_hat = lum(e * BRDF_ris)
    float bound;     // irradiance bound in E/pi units for firefly capping
    float reach;     // CHANGING: <0 means full distance d, >=0 means emitter radius; SUN: sun reach
    uvec3 skip;      // shadow ray skip owners (CHANGING)
    uint emitter;    // shadow ray emitter skip (CHANGING)
    uint flags;      // WF_UEV_FLAG_*
};

WfUnifiedEval wf_unified_eval_zero()
{
    WfUnifiedEval ev;
    ev.e = vec3(0.0);
    ev.l_dir = vec3(0.0);
    ev.y_or_dir = vec3(0.0);
    ev.target = 0.0;
    ev.bound = 0.0;
    ev.reach = 0.0;
    ev.skip = uvec3(0u);
    ev.emitter = 0u;
    ev.flags = 0u;
    return ev;
}

// Candidate selection, reuse and final shading must see the same lobe.
// A stochastic reservoir weight crossing 1 must never change the material.
vec3 wf_unified_specular(PtVertex v, vec3 l_dir, uint cls, bool still_lamp, bool has_emitter)
{
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
        return vec3(0.0);
    float scale = (cls == WF_DI_CLASS_CHANGING && has_emitter) ? smoothstep(0.08, 0.30, v.roughness)
        : (cls == WF_DI_CLASS_STATIC && !still_lamp) ? smoothstep(0.03, 0.12, v.roughness) : 1.0;
    if (scale == 0.0)
        return vec3(0.0);
    // Decouple diffuse bump-terminator wrap (lit) from GGX specular so bump ridges with tiny
    // nl = dot(v.n, l_dir) never amplify GGX by lit / nl (~20x).
    if ((cls == WF_DI_CLASS_STATIC && !still_lamp) || cls == WF_DI_CLASS_CHANGING)
    {
        float fl = max(dot(v.face, l_dir), 0.0);
        float nl = max(dot(v.n, l_dir), 0.0);
        float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
        scale *= min(nl / max(lit, 1.0e-6), 1.0);
        if (scale == 0.0)
            return vec3(0.0);
    }
    if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.roughness > 0.0)
    {
        if (cls == WF_DI_CLASS_STATIC)
            v.roughness = max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.16);
        else if (cls == WF_DI_CLASS_CHANGING)
            v.roughness = max(v.roughness, lt2_first_person(v.owner) ? 0.12 : 0.18);
    }
    return pt_specular(v, l_dir) * scale;
}

float wf_unified_target(PtVertex v, vec3 e, vec3 l_dir, bool allow_spec, bool back_foliage,
    uint cls, bool still_lamp, bool has_emitter)
{
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
        return wf_luminance(e * v.diffuse);
    vec3 response = v.diffuse * pt_diffuse_share(v, back_foliage ? -l_dir : l_dir);
    if (allow_spec && !back_foliage)
        response += wf_unified_specular(v, l_dir, cls, still_lamp, has_emitter);
    return wf_luminance(e * response);
}

// Evaluate a static lamp k in exact E/pi units (area-integrated so shift Jacobian in u_uv is 1.0),
// also returning pre-evaluated diff_share and spec_brdf so Stage 1B shades without computing GGX twice.
bool wf_unified_eval_static_shaded(PtVertex v, uint k, uint lamp_count, vec2 u_uv,
    out WfUnifiedEval ev, out vec3 diff_share, out vec3 spec_brdf)
{
    ev = wf_unified_eval_zero();
    diff_share = vec3(0.0);
    spec_brdf = vec3(0.0);
    if (k >= lamp_count)
        return false;
    vec3 y;
    float density, bound, area_scale;
    bool is_still;
    vec3 f = pt_wf_lamp_fast_ex(k, v.p, v.n, v.face, u_uv, y, density, bound, is_still, area_scale);
    if (!(density > 0.0) || !(wf_luminance(f) > 0.0))
        return false;
    vec3 to_l = y - v.p;
    float d2 = dot(to_l, to_l);
    if (!(d2 > 1.0e-12))
        return false;
    vec3 e = f * area_scale;
    vec3 l_dir = to_l * inversesqrt(d2);
    bool allow_spec = !pt_mirror(v) || is_still;
    float t;
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
    {
        diff_share = vec3(1.0);
        spec_brdf = vec3(0.0);
        t = wf_luminance(e * v.diffuse);
    }
    else
    {
        diff_share = pt_diffuse_share(v, l_dir);
        spec_brdf = allow_spec ? wf_unified_specular(v, l_dir, WF_DI_CLASS_STATIC, is_still, false) : vec3(0.0);
        t = wf_luminance(e * (v.diffuse * diff_share + spec_brdf));
    }
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;
    ev.e = e;
    ev.l_dir = l_dir;
    ev.y_or_dir = y;
    ev.target = t;
    ev.bound = bound;
    ev.flags = (allow_spec ? WF_UEV_FLAG_ALLOW_SPEC : 0u) | (is_still ? WF_UEV_FLAG_STILL_LAMP : 0u);
    return true;
}

bool wf_unified_eval_static(PtVertex v, uint k, uint lamp_count, vec2 u_uv, out WfUnifiedEval ev)
{
    vec3 unused_d, unused_s;
    return wf_unified_eval_static_shaded(v, k, lamp_count, u_uv, ev, unused_d, unused_s);
}

#ifdef WF_NEED_LIGHTS_DIRECT
// Keep the two contributions that define the sampling density. Re-evaluating
// either lobe after selection could give the winner a different response.
bool wf_unified_eval_changing(PtVertex v, uint row, uint exclude_flashlight, vec2 u_uv,
    out WfUnifiedEval ev, out vec3 diffuse, out vec3 specular)
{
    ev = wf_unified_eval_zero();
    if (row == 0xffffffffu || row == exclude_flashlight)
        return false;
    int r = int(row);
    vec4 t0 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(0, r), 0);
    vec4 t2 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(2, r), 0);
    int shape = int(t2.w + 0.5);
    if (shape == LT2_LIGHT_SUN)
        return false;
    vec4 t3 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(3, r), 0);
    if (t0.w > 0.0)
    {
        vec3 dl = v.p - t0.xyz;
        bool has_half_len = (shape == LT2_LIGHT_LINE || shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE);
        float max_r = t0.w + max(t3.x, 0.0) +
            (has_half_len ? max(t3.z, 0.0) : 0.0);
        if (dot(dl, dl) >= max_r * max_r)
            return false;
    }
    if (shape != LT2_LIGHT_LINE && shape != LT2_LIGHT_CAPSULE &&
        dot(v.face, t0.xyz - v.p) + max(t3.x, 0.15) +
            (shape == LT2_LIGHT_RECTANGLE ? max(t3.z, 0.0) : 0.0) <= 0.0)
        return false;
    Lt2LightMore m = lt2_light_more(row);
    if ((m.unlit != 0u && m.unlit == v.owner) || (m.flags & LT2_LIGHT_FLAG_STILL_COPY) != 0u)
        return false;
#ifdef WF_NO_PRIMARY_VIS
    if (m.emitter != 0u && v.owner != 0u)
    {
        if (lt2_first_person(v.owner) && (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u)
            return false;
        uint em_inst = min(m.emitter - 1u, SCENE_INSTANCES_MOST - 1u);
        uint em_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
            em_inst * SCENE_INSTANCE_WORDS + SCENE_INSTANCE_OBJECT;
        uint em_obj = table.words[em_at];
        if (em_obj != 0xffffffffu && (em_obj & 0xFFFFu) + 1u == v.owner)
            return false;
    }
#else
    if (m.emitter != 0u && m.emitter == v.instance + 1u)
        return false;
#endif
    vec4 t1 = texelFetch(lt2_float[LT2_IMAGE_LIGHTS], ivec2(1, r), 0);
    Lt2Light l = Lt2Light(t0, t1, t2, t3);
    bool glowing = (m.flags & LT2_LIGHT_FLAG_GLOWING) != 0u;
    vec3 q;
    vec3 e = wf_eval_changing_irradiance(v, l, m, u_uv, q);
    float e_lum = wf_luminance(e);
    vec3 to_l = q - v.p;
    float d2 = dot(to_l, to_l);
    if (!(e_lum > 0.0) || !(d2 > 1.0e-12))
        return false;
    vec3 l_dir = to_l * inversesqrt(d2);
    bool allow_spec = (m.flags & LT2_LIGHT_FLAG_NO_SPECULAR) == 0u && (!pt_mirror(v) || m.emitter == 0u);
    diffuse = e * pt_diffuse_share(v, l_dir);
    if (v.foliage)
        diffuse *= (1.0 - clamp(v.foliage_trans, 0.0, 0.50));
    if (any(isnan(diffuse)) || any(isinf(diffuse)))
        diffuse = vec3(0.0);
    diffuse = max(diffuse, vec3(0.0));
    bool use_area_mrp = allow_spec &&
        (shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE) &&
        (((m.flags & LT2_LIGHT_FLAG_AREA_MRP) != 0u) || ((own.seed.w & WF_FLAG_AREA_MRP) != 0u));
    if (use_area_mrp)
    {
        float fl = max(dot(v.face, l_dir), 0.0);
        float nl = max(dot(v.n, l_dir), 0.0);
        float lit = mix(fl, nl, smoothstep(0.02, 0.35, fl));
        float nl_ratio = min(nl / max(lit, 1.0e-6), 1.0);
        specular = e * wf_area_mrp_specular(v, l, m, shape, l_dir) * nl_ratio;
    }
    else
    {
        specular = allow_spec ? e * wf_unified_specular(v, l_dir, WF_DI_CLASS_CHANGING, false, m.emitter != 0u)
                              : vec3(0.0);
    }
    if (any(isnan(specular)) || any(isinf(specular)))
        specular = vec3(0.0);
    specular = max(specular, vec3(0.0));
    float t = wf_luminance(diffuse + specular);
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;

    bool carried = m.carrier != 0u && m.emitter == 0u &&
        (m.flags & (LT2_LIGHT_FLAG_FLASHLIGHT | LT2_LIGHT_FLAG_FIRST_PERSON)) == 0u;
    bool projectile = (m.flags & LT2_LIGHT_FLAG_PROJECTILE) != 0u;
    bool fp_self_light = lt2_first_person(v.owner) &&
        (m.flags & LT2_LIGHT_FLAG_FIRST_PERSON) != 0u &&
        (m.flags & LT2_LIGHT_FLAG_FLASHLIGHT) == 0u;

    ev.y_or_dir = q;
    ev.target = t;
    ev.reach = (m.emitter != 0u || carried || projectile ||
        shape == LT2_LIGHT_RECTANGLE || shape == LT2_LIGHT_CAPSULE) ? -1.0 : max(l.extent.x, 0.0);
    ev.skip = carried ? uvec3(0u) : uvec3(m.owner, m.carrier, fp_self_light ? v.owner : 0u);
    ev.emitter = carried ? (WF_EMITTER_OBJECT | m.carrier) : m.emitter;
    ev.flags = (glowing || projectile ? WF_UEV_FLAG_TRANSIENT : 0u) |
               (fp_self_light ? WF_UEV_FLAG_FP_SELF : 0u);
    return true;
}
#endif

// Evaluate a sun s in exact E/pi units.
bool wf_unified_eval_sun(PtVertex v, uint s, vec2 u_uv, out WfUnifiedEval ev)
{
    ev.e = vec3(0.0);
    ev.l_dir = vec3(0.0);
    ev.y_or_dir = vec3(0.0);
    ev.target = 0.0;
    ev.bound = 0.0;
    ev.reach = 0.0;
    ev.skip = uvec3(0u);
    ev.emitter = 0u;
    ev.flags = 0u;
    if (s >= uint(max(lt2_sun_count(), 0)))
        return false;
    Lt2Light sun = lt2_sun(int(s));
    vec3 sun_axis = normalize(sun.axis.xyz);
    vec3 l_raw = lt2_sun_direction(int(s), u_uv);
    float grazing_sun = min(dot(v.face, sun_axis), dot(v.n, sun_axis));
    float disk_w = smoothstep(0.02, 0.22, grazing_sun);
    vec3 l_dir = disk_w < 1.0 ? normalize(mix(sun_axis, l_raw, disk_w)) : l_raw;
    float nl = dot(v.n, l_dir);
    float fl = dot(v.face, l_dir);
    vec3 e = vec3(0.0);
    bool back_foliage = false;
    if (nl > 0.0 && fl > 0.0)
    {
        e = sun.colour.rgb * nl;
    }
    else if (v.foliage && nl < 0.0 && fl < 0.0)
    {
        e = sun.colour.rgb * (-nl * 0.35);
        back_foliage = true;
    }
    else
        return false;
    if (!(wf_luminance(e) > 0.0))
        return false;
    bool allow_spec = !back_foliage;
    float t = wf_unified_target(v, e, l_dir, allow_spec, back_foliage, WF_DI_CLASS_SUN, false, false);
    if (!(t > 0.0) || isnan(t) || isinf(t))
        return false;
    ev.e = e;
    ev.l_dir = l_dir;
    ev.y_or_dir = l_dir;
    ev.target = t;
    ev.bound = max(wf_luminance(sun.colour.rgb), 1.0);
    ev.reach = lt2_sun_reach(sun);
    ev.flags = (allow_spec ? WF_UEV_FLAG_ALLOW_SPEC : 0u) |
               (back_foliage ? WF_UEV_FLAG_BACK_FOLIAGE : 0u);
    return true;
}

// Only emitters with a persistent sampling domain can cross pixels or frames.
bool wf_eval_persistent(PtVertex v, uint cls, uint index, uint count, vec2 uv, out WfUnifiedEval ev)
{
    if (cls == WF_DI_CLASS_STATIC)
        return wf_unified_eval_static(v, index, count, uv, ev);
    if (cls == WF_DI_CLASS_SUN)
        return wf_unified_eval_sun(v, index, uv, ev);
    ev = wf_unified_eval_zero();
    return false;
}

#ifdef WF_NEED_RAY_OPS
// Only this traversal can certify visibility in persistent history. Keep
// owner exclusions and mask changes in the changing-light pass.
vec3 wf_persistent_visible(PtVertex v, vec3 origin, uint cls, WfUnifiedEval ev)
{
    vec3 vis_origin = origin;
    vec3 vis_dir;
    float vis_reach;
    if (cls == WF_DI_CLASS_SUN)
    {
        float cam_dist = length(pass.camera[0].xyz - v.p);
        vis_origin = (ev.flags & WF_UEV_FLAG_BACK_FOLIAGE) != 0u
            ? (v.p - v.face * wf_lift(v.p))
            : (lt2_first_person(v.owner)
                ? origin
                : (origin + v.face * min(v.owner == 0u ? (0.0005 + 1.0e-4 * cam_dist) : 0.002, 0.004)));
        vis_dir = ev.y_or_dir;
        vis_reach = ev.reach;
    }
    else
    {
        vec3 to = ev.y_or_dir - origin;
        float d = length(to);
        if (!(d > 0.0))
            return vec3(0.0);
        vis_dir = to / d;
        vis_reach = d;
    }
    return wf_visible(vis_origin, vis_dir, vis_reach, v.cone);
}

vec3 wf_changing_visible(PtVertex v, vec3 origin, WfUnifiedEval ev)
{
    vec3 to = ev.y_or_dir - origin;
    float d = length(to);
    if (!(d > 0.0))
        return vec3(0.0);
    float reach = ev.reach < 0.0 ? d : (d - ev.reach);
    if (!(reach > 0.0))
        return vec3(1.0);
    uint saved_mask = wf_ray_mask;
    if ((ev.flags & WF_UEV_FLAG_FP_SELF) != 0u)
        wf_ray_mask &= ~LT2_PATH_MASK_FIRST_PERSON;
    vec3 through = wf_path_visible(origin, to / d, reach, v.cone, ev.skip, ev.emitter);
    wf_ray_mask = saved_mask;
    return through;
}
#endif
#endif

// ---------- secondary hit shading (shared by shade_bsp & shade_model)
#ifdef WF_NEED_SECONDARY_SHADE
#ifndef WF_SECONDARY_BUDGET
#define WF_SECONDARY_BUDGET 1
#endif

// The default BSP sampler draws once from each half of the mixture. The
// global draw preserves support for lights absent from the nearby list.
bool wf_secondary_near_draw(bool paired, int draw, inout uint h)
{
    return paired ? draw == 0 : wf_random(h) < 0.5;
}

// The reservoir's mean weight estimates unshadowed luminance. Randomize
// visibility work for dim samples and compensate surviving rays. This
// preserves the expected signal even below the old hard cutoff.
float wf_secondary_shadow_probability(float mean_weight)
{
    return clamp(mean_weight / 0.004, 0.01, 1.0);
}

void wf_secondary_static_lamps(PtVertex v, vec3 origin, inout uint h, int candidates, bool paired, bool glossy_b2,
    out vec3 diffuse, out vec3 specular, out uint winner)
{
    diffuse = vec3(0.0);
    specular = vec3(0.0);
    winner = LT2_BAKE_NO_LAMP;
    uint count = wf_lamp_word(0u);
    float total = wf_lamp_float(2u);
    if (count == 0u || !(total > 0.0))
        return;
    uint alias_at = LT2_BAKE_LAMPS_AT + count * 16u, near_at = 0u;
    bool use_bvh = false;
    bool use_grid_near = false;
    bool near = false;
    if ((own.seed.w & WF_FLAG_LAMP_GRID) != 0u)
    {
        if (wf_lamp_bvh_ready(count))
            use_bvh = true;
        else
        {
            near = wf_grid_near_list(v.p + v.face * 0.15, count, near_at);
            use_grid_near = near;
        }
    }
    // Sunlit outdoor bounce hits whose underground facility lamps contribute < 2.5% of
    // local sun irradiance skip all static-lamp draws and the secondary static shadow ray.
    if (use_bvh && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && lt2_sun_count() > 0)
    {
        Lt2Light s0 = lt2_sun(0);
        float sn = max(dot(v.face, normalize(s0.axis.xyz)), 0.0);
        float sun_floor = wf_luminance(s0.colour.rgb) * sn * 0.025;
        if (sun_floor > 0.01)
        {
            uint root_idx = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
            uint root_meta_unused;
            if (wf_bvh_importance(root_idx, v.p, v.face, true, root_meta_unused) < max(sun_floor, 0.015))
                return;
        }
    }
    if (!use_bvh && !near && (own.seed.w & WF_FLAG_LAMP_GRID) == 0u)
        near = wf_near_list(v.triangle, count, near_at);
#ifdef WF_USE_PT_SECONDARY
    bool secondary = !use_bvh && pt_secondary_key != 0u;
    uvec3 ids = secondary ? pt_secondary_ids(count) : uvec3(0u);
    bool use_ids = (own.read.w & 1) != 0 && any(notEqual(ids, uvec3(0u)));
    float original_share = 1.0 - dot(vec3(notEqual(ids, uvec3(0u))), vec3(1.0 / 6.0));
#endif
    float sum = 0.0, chosen_target = 0.0;
    vec3 chosen_f = vec3(0.0), chosen_y = vec3(0.0);
    uint chosen_k = LT2_BAKE_NO_LAMP;
    float u0_bvh = use_bvh ? wf_random(h) : 0.0;
    uint regir_base = 0u;
    bool regir_c0 = false;
    bool sec_regir_on = (own.seed.w & WF_FLAG_SECONDARY_REGIR) != 0u;
    bool use_regir_bounce = sec_regir_on && use_bvh &&
        wf_regir_cell_lookup_ex(v.p, v.face, wf_random_pair(h), count, regir_base, regir_c0);
    // Wave 18B: Secondary-Vertex ReGIR draws 8 stratified L2-resident candidates per indoor bounce
    // (4 on sunlit/bounce-2) vs 2 Light-BVH descents, picking the locally dominant front-facing
    // corridor emitter at near-zero cost while falling back cleanly to Light BVH if empty/OOB.
    bool indoor_bounce = (lt2_sun_count() == 0) ||
        (lt2_buffers[WF_BUF_COUNTS].words[12] == 0u && lt2_buffers[WF_BUF_COUNTS].words[13] == 0u);
    int eff_candidates = use_regir_bounce
        ? (indoor_bounce ? ((paired || candidates >= 4) ? 8 : 4) : 4)
        : candidates;
    uint regir_stride = use_regir_bounce ? max(WF_REGIR_SLOTS / uint(max(eff_candidates, 1)), 1u) : 1u;
    uint regir_mask = regir_stride - 1u;
    bool saw_valid_regir = false;
    for (int m = 0; m < eff_candidates; ++m)
    {
        uint k;
        float listed = 0.0;
        bool lookup = false;
        if (use_regir_bounce)
        {
            uint rslot = (uint(m) * regir_stride + (wf_next(h) & regir_mask)) & (WF_REGIR_SLOTS - 1u);
            uint rword = lt2_buffers[WF_BUF_REGIR].words[regir_base + rslot];
            uint rk = rword & 0xFFFFu;
            k = rk == 0xFFFFu ? LT2_BAKE_NO_LAMP : rk;
            listed = wf_unpack_e6m10(rword >> 16u);
            if (k < count && listed > 0.0)
                saw_valid_regir = true;
        }
        else if (use_bvh)
        {
            float u_bvh = fract(u0_bvh + float(m) / float(eff_candidates));
            k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, listed);
        }
        else
        {
#ifdef WF_USE_PT_SECONDARY
        uint id = 0u;
        if (use_ids)
        {
            uint slot = uint(wf_random(h) * 6.0);
            if (slot < 3u)
                id = ids[slot];
        }
        if (id != 0u)
        {
            k = id - 1u;
            lookup = near;
        }
        else
#endif
        if (near && wf_secondary_near_draw(paired, m, h))
            k = use_grid_near ? wf_grid_near_draw(near_at, wf_random(h), listed) : wf_near_draw(near_at, wf_random(h), listed);
        else
        {
            uint bucket = min(uint(wf_random(h) * float(count)), count - 1u);
            k = wf_random(h) < wf_lamp_float(alias_at + 2u * bucket) ? bucket :
                wf_lamp_word(alias_at + 2u * bucket + 1u);
            lookup = near;
        }
        }
        if (k >= count)
            continue;
        vec2 xi = wf_random_pair(h);
        vec3 y;
        float density, bound;
#ifdef WF_SECONDARY_FAST_LAMP
        vec3 f = pt_wf_lamp_fast(k, v.p, v.n, v.face, xi, y, density, bound);
#else
        vec3 f = pt_wf_lamp_draw(k, v.p, v.n, v.face, xi, false, y, density, bound);
#endif
        float f_lum = wf_luminance(f);
        float target = f_lum > 0.0 ? pt_lamp_target(v, f, y, k) : 0.0;
        if (!(target > 0.0) || !(density > 0.0) || isinf(target))
            continue;
        float chance;
        if (use_bvh)
            chance = listed;
        else
        {
            if (lookup)
                listed = use_grid_near ? wf_grid_near_chance(near_at, k) : wf_near_chance(near_at, k);
            float powered = wf_lamp_float(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total;
            chance = near ? 0.5 * (powered + listed) : powered;
#ifdef WF_USE_PT_SECONDARY
            if (use_ids)
                chance = original_share * chance + dot(vec3(equal(ids, uvec3(k + 1u))), vec3(1.0 / 6.0));
#endif
        }
        float q = chance * density;
        float brdf_ratio = target / max(f_lum, 1.0e-12);
        // Bound secondary RIS weight by irradiance in playable mode (never divide by tiny chance,
        // which injected 100x fireflies into SHaRC voxels and flashed walls behind panels).
        float max_w = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
            ? min(16.0 * bound, 32.0)
            : (bound * min(brdf_ratio, 8.0)) / max(chance, 1.0e-6);
        float weight = q > 0.0 ? min(target / q, max_w) : 0.0;
        if (!(weight > 0.0) || isinf(weight))
            continue;
        sum += weight;
        if (wf_random(h) * sum < weight)
        {
            chosen_target = target;
            chosen_f = f;
            chosen_y = y;
            chosen_k = k;
        }
    }
    float denom_candidates = float(eff_candidates);
    // Clean Light-BVH fallback if every sampled slot in the ReGIR cell was unpopulated (0xFFFFu).
    if (use_regir_bounce && !saw_valid_regir)
    {
        denom_candidates = float(candidates);
        for (int m = 0; m < candidates; ++m)
        {
            float listed = 0.0;
            float u_bvh = fract(u0_bvh + float(m) / float(candidates));
            uint k = wf_lamp_bvh_draw(v.p, v.face, true, u_bvh, listed);
            if (k >= count || !(listed > 0.0))
                continue;
            vec2 xi = wf_random_pair(h);
            vec3 y;
            float density, bound;
#ifdef WF_SECONDARY_FAST_LAMP
            vec3 f = pt_wf_lamp_fast(k, v.p, v.n, v.face, xi, y, density, bound);
#else
            vec3 f = pt_wf_lamp_draw(k, v.p, v.n, v.face, xi, false, y, density, bound);
#endif
            float f_lum = wf_luminance(f);
            float target = f_lum > 0.0 ? pt_lamp_target(v, f, y, k) : 0.0;
            if (!(target > 0.0) || !(density > 0.0) || isinf(target))
                continue;
            float q = listed * density;
            float brdf_ratio = target / max(f_lum, 1.0e-12);
            float max_w = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
                ? min(16.0 * bound, 32.0)
                : (bound * min(brdf_ratio, 8.0)) / max(listed, 1.0e-6);
            float weight = q > 0.0 ? min(target / q, max_w) : 0.0;
            if (!(weight > 0.0) || isinf(weight))
                continue;
            sum += weight;
            if (wf_random(h) * sum < weight)
            {
                chosen_target = target;
                chosen_f = f;
                chosen_y = y;
                chosen_k = k;
            }
        }
    }
    if (!(chosen_target > 0.0))
        return;
    if (paired)
    {
        float keep = wf_secondary_shadow_probability(sum / denom_candidates);
        if (keep < 1.0)
        {
            if (wf_random(h) >= keep)
                return;
            sum /= keep;
        }
    }
    else if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u && sum < 0.00025 * denom_candidates)
        return;
    vec3 ray = chosen_y - origin;
    float length_to = length(ray);
    if (!(length_to > 0.0))
        return;
    vec3 e = chosen_f * (sum / (denom_candidates * chosen_target)) *
        wf_visible(origin, ray / length_to, length_to, v.cone);
    vec3 to_l = chosen_y - v.p;
    if (dot(to_l, to_l) > 0.0)
    {
        vec3 l = normalize(to_l);
        diffuse = e * pt_diffuse_share(v, l);
        uint kind = wf_lamp_word(LT2_BAKE_LAMPS_AT + chosen_k * 16u + 3u) & 255u;
        if (!pt_mirror(v) || kind == LT2_BAKE_LAMP_STILL)
        {
            float lamp_spec = (glossy_b2 && kind != LT2_BAKE_LAMP_STILL && v.roughness < 0.08)
                ? smoothstep(0.0, 0.08, v.roughness) : 1.0;
            if (lamp_spec > 0.0)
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
                specular = e * pt_specular(vs, l) * (lamp_spec * nl_ratio);
            }
        }
        if (any(isnan(diffuse)) || any(isinf(diffuse)))
            diffuse = vec3(0.0);
        if (any(isnan(specular)) || any(isinf(specular)))
            specular = vec3(0.0);
        if ((own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        {
            float spec_lum = wf_luminance(specular);
            if (spec_lum > 2.0)
                specular *= 2.0 / spec_lum;
            float rad_lum = wf_luminance(v.diffuse * diffuse + specular);
            if (rad_lum > 4.5)
            {
                float scale = 4.5 / rad_lum;
                diffuse *= scale;
                specular *= scale;
            }
        }
        winner = chosen_k;
    }
}

#ifdef WF_USE_SHARC
// Resolve or claim the bucket per lane, then combine coherent samples in
// sharc_add_sample without serializing the subgroup over distinct voxels.
void wf_sharc_accumulate(vec3 p, vec3 face, vec3 cam_pos, vec3 radiance)
{
    if (any(isnan(radiance)) || any(isinf(radiance)) || any(lessThan(radiance, vec3(0.0))))
        return;
    if (any(isnan(p)) || any(isinf(p)) || any(isnan(cam_pos)) || any(isinf(cam_pos)))
        return;

    vec3 rad = min(radiance, vec3(SHARC_MAX_RADIANCE));
    uvec3 key = sharc_hash_key(p, face, cam_pos);

    uint slot = 0xFFFFFFFFu;
    uint first_empty = SHARC_PROBE_LIMIT;
    for (uint probe = 0u; probe < SHARC_PROBE_LIMIT; ++probe)
    {
        uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
        uint at = bucket * SHARC_WORDS_PER_BUCKET;
        uint k0 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 0u], 0u);
        if (k0 == 0u)
        {
            if (first_empty == SHARC_PROBE_LIMIT)
                first_empty = probe;
            continue;
        }
        if (k0 == key.x)
        {
            uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 1u], 0u);
            if (k1 == key.y)
            {
                slot = at;
                break;
            }
            if (k1 == 0u)
                return;
        }
    }

    if (slot == 0xFFFFFFFFu)
    {
        for (uint probe = first_empty; probe < SHARC_PROBE_LIMIT; ++probe)
        {
            uint bucket = (key.z + probe) & SHARC_BUCKET_MASK;
            uint at = bucket * SHARC_WORDS_PER_BUCKET;
            uint prev = atomicCompSwap(lt2_buffers[SHARC_BUF].words[at + 0u], 0u, key.x);
            if (prev == 0u)
            {
                atomicExchange(lt2_buffers[SHARC_BUF].words[at + 1u], key.y);
                slot = at;
                break;
            }
            if (prev == key.x)
            {
                uint k1 = atomicOr(lt2_buffers[SHARC_BUF].words[at + 1u], 0u);
                if (k1 == key.y)
                {
                    slot = at;
                    break;
                }
                if (k1 == 0u)
                    return;
            }
        }
    }

    if (slot != 0xFFFFFFFFu)
        sharc_add_sample(slot, rad);
}
#endif

void wf_shade_secondary_vertex(PtVertex v, vec3 emission_if_delta, vec3 primary_weight, vec3 ray_through,
    uint ray_idx, uint packed_flags, inout uint h, bool delta, bool sharc_eligible, bool spec_capture, float hit_t,
    float ray_cone_y)
{
    bool specular_path = (packed_flags & WF_RAY_FLAG_SPECULAR) != 0u;
    float em_w = delta ? 1.0 : (specular_path ? (1.0 - smoothstep(0.03, 0.12, sqrt(max(ray_cone_y, 0.0)))) : 0.0);
#ifdef WF_HAVE_FP16
    f16vec3 pw_h = wf_to_f16_rad(primary_weight);
    f16vec3 rt_h = wf_to_f16_rad(ray_through);
    f16vec3 em_h = em_w > 0.0 ? wf_to_f16_rad(max(emission_if_delta, vec3(0.0)) * em_w) : f16vec3(0.0);
#endif
    vec3 origin = v.p + v.face * wf_lift(v.p);
    vec3 diffuse, specular;
    uint winner;
#ifdef WF_HAVE_FP16
    bool want_glossy_b2 = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.owner == 0u && specular_path && !sharc_eligible &&
        v.roughness < 0.15 && any(greaterThan(max(v.f0, v.f90), vec3(0.05))) &&
        wf_luminance(vec3(pw_h) * vec3(rt_h) * max(v.f0, v.f90)) >= 0.008;
#else
    bool want_glossy_b2 = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && v.owner == 0u && specular_path && !sharc_eligible &&
        v.roughness < 0.15 && any(greaterThan(max(v.f0, v.f90), vec3(0.05))) &&
        wf_luminance(primary_weight * ray_through * max(v.f0, v.f90)) >= 0.008;
#endif
    bool playable_bounce = (own.seed.w & WF_FLAG_PLAYABLE) != 0u && !delta;
    int candidates = playable_bounce && lt2_sun_count() > 0 ? 2 : 4;
    bool paired = false;
#ifdef WF_USE_PT_SECONDARY
    if ((own.seed.w & WF_FLAG_SECONDARY_GUIDED) != 0u)
    {
        pt_secondary_receiver(v.triangle, v.v);
        candidates = pt_secondary_key != 0u ? max(own.read.z, 1) : 4;
    }
    else
    {
        pt_secondary_key = 0u;
        paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
        if (paired)
            candidates = 2;
    }
#else
    paired = WF_SECONDARY_BUDGET != 0 && playable_bounce;
    if (paired)
        candidates = 2;
#endif
    wf_secondary_static_lamps(v, origin, h, candidates, paired, want_glossy_b2, diffuse, specular, winner);
#ifdef WF_USE_PT_SECONDARY
    if (pt_secondary_key != 0u && winner != LT2_BAKE_NO_LAMP)
        pt_secondary_record(winner, wf_luminance(v.diffuse * diffuse + specular));
#endif
    vec2 unused_wl = vec2(0.0);
    wf_direct_suns_and_changing(v, origin, h, false, diffuse, specular, unused_wl);

#ifdef WF_HAVE_FP16
    f16vec3 rad_h = wf_to_f16_rad(vec3(em_h) + v.diffuse * diffuse + specular);
    // View-independent diffuse radiance for SHaRC accumulation (never poison diffuse cache voxels
    // with view-dependent glossy specular highlights from random incoming bounce directions).
    f16vec3 sharc_rad_h = wf_to_f16_rad(v.diffuse * diffuse);
#else
    vec3 rad = (em_w > 0.0 ? max(emission_if_delta, vec3(0.0)) * em_w : vec3(0.0)) + v.diffuse * diffuse + specular;
    // View-independent diffuse radiance for SHaRC accumulation (never poison diffuse cache voxels
    // with view-dependent glossy specular highlights from random incoming bounce directions).
    vec3 sharc_rad = v.diffuse * diffuse;
#endif

    // Unified terminal bounce ray: handles sky visibility (on miss), recursive multi-bounce SHaRC
    // GI (on SHaRC-eligible hits), AND targeted 2-bounce glossy/specular reflections on shiny
    // non-SHaRC hits (mirrors, chrome, polished armor) in a SINGLE rayQueryEXT.
    // Skip terminal sky rays on sealed interior frames where neither primary pixels nor first-bounce
    // rays saw the sky. Multi-bounce closest-hit rays still evaluate sky if one escapes through an opening.
    bool want_sky = lt2_sky_tag_count() > 0u &&
        (lt2_buffers[WF_BUF_COUNTS].words[12] != 0u || (own.seed.w & WF_FLAG_PLAYABLE) == 0u);
    float dyn_sky_rr = 1.0;
    if (want_sky && !sharc_eligible && !specular_path && (own.seed.w & WF_FLAG_PLAYABLE) != 0u && hit_t > 1.5)
    {
        if ((wf_next(h) & 1u) != 0u)
            want_sky = false;
        else
            dyn_sky_rr = 2.0;
    }
#ifdef WF_USE_SHARC
    // Unbiased Russian roulette on multi-bounce SHaRC continuation rays: dark metallic surfaces
    // (low diffuse albedo) skip most bounce-2 closest-hit BVH traversals while SHaRC averages the
    // survived samples to exact multi-bounce radiance.
    bool want_multibounce = false;
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float mb_albedo = max(v.diffuse.r, max(v.diffuse.g, v.diffuse.b));
        float mb_p = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
            ? (mb_albedo >= 0.02 ? clamp(mb_albedo, 0.20, 0.85) : 0.0)
            : 1.0;
        want_multibounce = mb_p >= 1.0 || (mb_p > 0.0 && wf_random(h) < mb_p);
    }
#else
    bool want_multibounce = false;
#endif
    if (want_sky || want_multibounce || want_glossy_b2)
    {
        float f = max(v.f0.r, max(v.f0.g, v.f0.b));
        bool glossy_surface = any(greaterThan(max(v.f0, v.f90), vec3(0.0)));
        float chance;
        bool glossy;
        if (want_glossy_b2 && !want_sky && !want_multibounce)
        {
            chance = 1.0;
            glossy = true;
        }
        else if (want_glossy_b2 && want_sky)
        {
            chance = all(equal(min(v.f0, v.f90), vec3(1.0))) ? 1.0 : clamp(max(f, 0.5), 0.5, 0.90);
            glossy = wf_random(h) < chance;
        }
        else
        {
            chance = !glossy_surface ? 0.0 : all(equal(min(v.f0, v.f90), vec3(1.0))) ? 1.0 : clamp(f, 0.15, 0.85);
            // When there is no sky (pure interior), always shoot a diffuse cosine ray for multi-bounce GI.
            glossy = want_sky && (wf_random(h) < chance);
        }
        bool term_delta = glossy && pt_mirror(v);
        vec3 b_ray, b_w = vec3(1.0);
        bool valid = true;
        if (glossy)
        {
            float alpha = max(v.roughness * v.roughness, 0.001);
            vec2 u_spec = wf_random_pair(h);
            vec3 hv = term_delta ? v.n : pt_visible_normal(v.v, v.n, alpha, u_spec);
            b_ray = reflect(-v.v, hv);
            vec3 shade_n = v.n;
            if (dot(v.face, b_ray) <= 0.0 || dot(shade_n, b_ray) <= 0.0)
            {
                // Bumped-normal reflection pointed below the geometric triangle: fall back to
                // reflecting around v.face so bumped chrome bevels don't drop bounce-2.
                shade_n = v.face;
                hv = term_delta ? v.face : pt_visible_normal(v.v, v.face, alpha, u_spec);
                b_ray = reflect(-v.v, hv);
                if (dot(v.face, b_ray) <= 0.0)
                {
                    hv = v.face;
                    b_ray = reflect(-v.v, v.face);
                }
                float face_r = dot(v.face, b_ray);
                if (face_r < 0.08)
                    b_ray = normalize(b_ray + v.face * (0.08 - face_r));
            }
            float nv = max(dot(shade_n, v.v), 1.0e-4), nl = max(dot(shade_n, b_ray), 1.0e-4);
            float sv = pt_smith(nv, alpha * alpha), sl = pt_smith(nl, alpha * alpha);
            float ratio = nl * (nv + sv) / max(nl * sv + nv * sl, 1.0e-9);
            b_w = pt_fresnel(v, max(dot(v.v, hv), 0.0)) * (ratio / chance);
        }
        else
        {
            b_ray = wf_cosine(v.n, wf_random_pair(h));
            float diff_pdf = want_sky ? max(1.0 - chance, 0.05) : 1.0;
            b_w = v.diffuse * pt_diffuse_share(v, b_ray) / diff_pdf;
        }
        if (valid && dot(v.face, b_ray) > 0.0 && any(greaterThan(b_w, vec3(0.0))))
        {
            vec3 sky = want_sky ? lt2_sky_tag(b_ray) : vec3(0.0);
#ifdef WF_HAVE_FP16
            bool need_sky_ray = want_sky && wf_luminance(sky) >= 0.002 && wf_luminance(b_w * sky) >= 0.0003 &&
                (sharc_eligible || wf_luminance(vec3(pw_h) * vec3(rt_h) * b_w * sky) >= 0.0004);
#else
            bool need_sky_ray = want_sky && wf_luminance(sky) >= 0.002 && wf_luminance(b_w * sky) >= 0.0003 &&
                (sharc_eligible || wf_luminance(primary_weight * ray_through * b_w * sky) >= 0.0004);
#endif
            bool need_mb_ray = want_multibounce && !glossy;
            bool need_glossy_b2_ray = want_glossy_b2 && glossy;
            bool need_closest_hit = need_mb_ray || need_glossy_b2_ray;
            if (need_sky_ray || need_closest_hit)
            {
#ifdef WF_HAVE_FP16
                f16vec3 b_w_h = wf_to_f16_rad(b_w);
                f16vec3 sky_h = wf_to_f16_rad(sky);
#endif
                vec2 b_cone = vec2(v.cone.x, glossy ? v.roughness * v.roughness : wf_cone_spread(1.0 / LT2_BAKE_PI));
                rayQueryEXT bq;
                float nearest_glass = uintBitsToFloat(0x7f800000u);
                // When only checking sky visibility, terminate on the first opaque blocker instead of
                // doing a full closest-hit BVH traversal.
                uint b_flags = need_closest_hit ? 0u : gl_RayFlagsTerminateOnFirstHitEXT;
                LT2_RAY_WALK(bq, rayQueryInitializeEXT(bq, scene, b_flags, wf_ray_mask, origin, 0.0, b_ray, LT2_BAKE_REACH))
                {
                    uint glass;
                    if (wf_blocks(bq, b_ray, glass))
                        rayQueryConfirmIntersectionEXT(bq);
                    else if (glass != 0u)
                        nearest_glass = min(nearest_glass, rayQueryGetIntersectionTEXT(bq, false));
                }
                if (rayQueryGetIntersectionTypeEXT(bq, true) == gl_RayQueryCommittedIntersectionNoneEXT)
                {
                    if (need_sky_ray || (need_glossy_b2_ray && want_sky) || (need_mb_ray && lt2_sky_tag_count() > 0u))
                    {
#ifdef WF_HAVE_FP16
                        vec3 miss_sky = want_sky ? vec3(sky_h) : lt2_sky_tag(b_ray);
#else
                        vec3 miss_sky = want_sky ? sky : lt2_sky_tag(b_ray);
#endif
#ifdef LT_SKY_GLSL
                        if (need_glossy_b2_ray && want_sky)
                            miss_sky = wf_sample_captured_sky(b_ray, term_delta, b_cone.y, miss_sky);
                        else if (want_sky)
                            miss_sky = wf_diffuse_sky(b_ray, miss_sky);
#endif
                        vec3 through = nearest_glass <= LT2_BAKE_REACH ?
                            wf_transmission(origin, b_ray, LT2_BAKE_REACH, b_cone) : vec3(1.0);
#ifdef WF_HAVE_FP16
                        vec3 sky_add = vec3(b_w_h) * miss_sky * through * dyn_sky_rr;
#else
                        vec3 sky_add = b_w * miss_sky * through * dyn_sky_rr;
#endif
                        if (need_glossy_b2_ray)
                        {
                            float sl = wf_luminance(sky_add);
                            if (sl > 12.0)
                                sky_add *= 12.0 / sl;
                        }
#ifdef WF_HAVE_FP16
                        rad_h = wf_to_f16_rad(vec3(rad_h) + sky_add);
                        if (!glossy)
                            sharc_rad_h = wf_to_f16_rad(vec3(sharc_rad_h) + sky_add);
#else
                        rad += sky_add;
                        if (!glossy)
                            sharc_rad += sky_add;
#endif
                    }
                }
#ifdef WF_USE_SHARC
                else if (need_mb_ray || need_glossy_b2_ray)
                {
                    // Extract ALL committed hit fields from bq BEFORE any wf_transmission() call so
                    // two rayQueryEXT handles are NEVER live simultaneously (RADV requirement).
                    float bt = rayQueryGetIntersectionTEXT(bq, true);
                    uint bsbt = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(bq, true));
                    uint bmesh = bsbt & (HIT_MESHES - 1u);
                    uint binst = uint(rayQueryGetIntersectionInstanceIdEXT(bq, true));
                    uint bgeom = uint(rayQueryGetIntersectionGeometryIndexEXT(bq, true));
                    uint bprim_raw = uint(rayQueryGetIntersectionPrimitiveIndexEXT(bq, true));
                    mat4x3 b_to_world = rayQueryGetIntersectionObjectToWorldEXT(bq, true);

                    bool b_is_bsp = bmesh == table.words[LT2_BAKE_HEADER + 1u];
                    bool b_is_still = false;
                    bool b_is_skinned = false;
                    if (!b_is_bsp)
                    {
                        uint binst_at = pass.scene_at.x + SCENE_INSTANCE_OFFSET + pass.scene_at.y * SCENE_INSTANCE_COPY +
                            min(binst, SCENE_INSTANCES_MOST - 1u) * SCENE_INSTANCE_WORDS;
                        b_is_skinned = table.words[binst_at + SCENE_INSTANCE_SKINNED] != 0u;
                        b_is_still = (table.words[binst_at + SCENE_INSTANCE_FLAGS] & (SCENE_INSTANCE_STILL_BIT | SCENE_INSTANCE_SHARC_BIT)) != 0u &&
                            !b_is_skinned;
                    }
                    if (b_is_bsp || b_is_still || need_glossy_b2_ray)
                    {
                        uint rec = bmesh << 2, attrs = table.words[rec + 1u];
                        if (attrs != 0u)
                        {
                            uint bprim = bprim_raw + (bgeom == 1u ? table.words[rec + 3u] : 0u);
                            uint bmat_word = table.words[table.words[rec + 2u] + (bprim >> 1)];
                            uint bmat = (bmat_word >> ((bprim & 1u) << 4)) & 0xFFFFu;
                            vec3 bface = -b_ray;
                            bool b_backface = false;
                            if (!b_is_skinned)
                            {
                                // Wave 67: 1-load precomputed oct16 face normal (replaces 13 scattered SSBO loads).
                                uint btris = (attrs - table.words[rec]) / 3u;
                                uint bmats = table.words[rec + 2u];
                                uint bface_at = bmats + (btris + 1u) / 2u + ((bmats - attrs) >> 1u);
                                bface = lt2_unfold(unpackSnorm2x16(table.words[bface_at + bprim]));
                                if (b_is_bsp)
                                {
                                    b_backface = dot(bface, b_ray) > 0.0;
                                }
                                else
                                {
                                    bface = mat3(b_to_world) * bface;
                                    float bf2 = dot(bface, bface);
                                    bface = bf2 > 0.0 ? bface * inversesqrt(bf2) : -b_ray;
                                    if (dot(bface, b_ray) > 0.0)
                                        bface = -bface;
                                }
                            }
                            if (!b_backface)
                            {
                                vec3 bp = origin + b_ray * bt;
                                vec3 brad = vec3(0.0);
                                bool have_sharc = false;
                                if ((own.seed.w & WF_FLAG_SHARC) != 0u)
                                {
                                    vec3 bquery = sharc_jitter_pos(bp, bface, pass.camera[0].xyz, wf_random_pair(h));
                                    have_sharc = sharc_query(bquery, bface, pass.camera[0].xyz, brad) ||
                                        sharc_query_lod(bp, bface, pass.camera[0].xyz, 1, brad);
                                }
                                if (need_glossy_b2_ray)
                                {
                                    vec3 b_emit = vec3(0.0);
                                    if (v.roughness < 0.08 && bmat < LT2_MATERIALS_MOST)
                                    {
                                        uint eat = HIT_EVALS + bmat * 32u;
                                        b_emit = max(uintBitsToFloat(uvec3(
                                            table.words[eat + 28u], table.words[eat + 29u], table.words[eat + 30u])), vec3(0.0));
                                        b_emit *= (1.0 - smoothstep(0.0, 0.08, v.roughness));
                                    }
                                    vec3 b2_rad = b_emit + (have_sharc ? min(brad, vec3(8.0)) :
                                        (want_sky ? lt2_sky_tag(bface) * 0.12 : vec3(0.0)));
                                    if (any(greaterThan(b2_rad, vec3(0.0))))
                                    {
                                        vec3 through = nearest_glass <= bt ? wf_transmission(origin, b_ray, bt, b_cone) : vec3(1.0);
#ifdef WF_HAVE_FP16
                                        vec3 b2_add = min(vec3(b_w_h), vec3(1.5)) * b2_rad * through;
#else
                                        vec3 b2_add = min(b_w, vec3(1.5)) * b2_rad * through;
#endif
                                        float b2_lum = wf_luminance(b2_add);
                                        if (b2_lum > 12.0)
                                            b2_add *= 12.0 / b2_lum;
#ifdef WF_HAVE_FP16
                                        rad_h = wf_to_f16_rad(vec3(rad_h) + b2_add);
#else
                                        rad += b2_add;
#endif
                                    }
                                }
                                else if (need_mb_ray && have_sharc)
                                {
                                    vec3 through = nearest_glass <= bt ? wf_transmission(origin, b_ray, bt, b_cone) : vec3(1.0);
                                    // Spectral-radius contraction (<= 0.92) prevents multi-bounce energy runaway
                                    // without systematically discarding 28% of bounce-2+ indirect lighting.
                                    float mb_p_hit = (own.seed.w & WF_FLAG_PLAYABLE) != 0u
                                        ? clamp(max(v.diffuse.r, max(v.diffuse.g, v.diffuse.b)), 0.20, 0.85)
                                        : 1.0;
                                    vec3 mb_w = min((v.diffuse / mb_p_hit) * pt_diffuse_share(v, b_ray), vec3(0.92));
                                    vec3 mb_add = mb_w * min(brad, vec3(8.0)) * through;
#ifdef WF_HAVE_FP16
                                    rad_h = wf_to_f16_rad(vec3(rad_h) + mb_add);
                                    sharc_rad_h = wf_to_f16_rad(vec3(sharc_rad_h) + mb_add);
#else
                                    rad += mb_add;
                                    sharc_rad += mb_add;
#endif
                                }
                            }
                        }
                    }
                }
#endif
            }
        }
    }
#ifdef WF_HAVE_FP16
    vec3 rad = vec3(rad_h);
    vec3 sharc_rad = vec3(sharc_rad_h);
    vec3 out_rt = vec3(rt_h);
    vec3 out_pw = vec3(pw_h);
#else
    vec3 out_rt = ray_through;
    vec3 out_pw = primary_weight;
#endif
#ifdef WF_USE_SHARC
    if (sharc_eligible && (own.seed.w & WF_FLAG_SHARC) != 0u)
    {
        float s_lum = wf_luminance(sharc_rad);
        vec3 s_clamped = s_lum > 8.0 ? sharc_rad * (8.0 / s_lum) : sharc_rad;
        wf_sharc_accumulate(v.p, v.face, pass.camera[0].xyz, s_clamped);
        // On 1/32 refresh rays, return the smooth jittered SHaRC radiance if the cell is already
        // warm so refresh pixels don't pop as single-pixel sparkles against 31/32 cached neighbors.
        // Keep close-crevice hits (hit_t < 0.06) live so contact lighting isn't washed out by SHaRC.
        if (hit_t >= 0.06 && !specular_path)
        {
            vec3 query_p = sharc_jitter_pos(v.p, v.face, pass.camera[0].xyz, wf_random_pair(h));
            vec3 cached_rad;
            if (sharc_query(query_p, v.face, pass.camera[0].xyz, cached_rad))
            {
                rad = cached_rad;
                sharc_rad = cached_rad;
            }
        }
    }
#endif
    bool first_diffuse = (packed_flags & WF_RAY_FLAG_SPECULAR) == 0u &&
        (packed_flags & WF_RAY_FLAG_FIRST_DIFFUSE) != 0u;
    if (first_diffuse && (own.seed.w & WF_FLAG_RESTIR_GI) != 0u)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
        float ht = max(hit_t, 1.0e-4);
        bool x2_glossy = any(greaterThan(max(v.f0, v.f90), vec3(0.05))) && v.roughness < 0.35;
        uint pt_meta = ((own.read.w & WF_READ_FLAG_RESTIR_PT) != 0)
            ? wf_pt_pack_meta(v.roughness, x2_glossy, want_glossy_b2, want_multibounce || want_glossy_b2)
            : 0u;
        wf_gi_store_init_pt(ray_pixel, (-v.v) * ht, ht, out_rt * rad, v.face, pt_meta);
    }
    else if (spec_capture)
    {
        ivec2 ray_pixel = ivec2(int(packed_flags & 0x3FFFu), int((packed_flags >> 14u) & 0x3FFFu));
#if WF_DIRECTIONAL
        // The cache accumulator excludes specular direct lighting, glossy
        // terminal paths and reflected sky. Those depend on the outgoing
        // direction at v, which changes when the path is reconnected.
        vec3 reusable, local;
        wf_spec_split(out_rt * rad, out_rt * sharc_rad,
            (own.seed.w & WF_FLAG_PLAYABLE) != 0u ? 8.0 : 32.0, reusable, local);
        ivec2 rc = wf_res_coord(ray_pixel);
        imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_POS], rc,
            wf_res_pack_pos(vec4(v.p, max(hit_t, 1.0e-4)), v.face, 1u, v.roughness, true));
        imageStore(lt2_uint_out[WF_IMG_SPEC_INIT_RAD], rc,
            uvec4(wf_pack_rgb9e5(reusable), wf_pack_rgb9e5(local), 0u, 0u));
#else
        wf_spec_store_init(ray_pixel, v.p, max(hit_t, 1.0e-4), out_rt * rad, v.face);
#endif
    }
    else
    {
        wf_result_add(ray_idx, out_pw * out_rt * rad);
    }
}
#endif

#endif // LT2_PT_WF_HISTORY_GLSL
