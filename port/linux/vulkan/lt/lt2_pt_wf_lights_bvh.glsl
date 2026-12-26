// LT2_PT_WF_LIGHTS_BVH.GLSL
//
// Wavefront path tracer Light BVH sub-module (3c/4): lightweight subtree ID helper
// (available without WF_NEED_LAMPS for Stage 1C visibility feedback) and Conty & Kulla
// (2018) hierarchical Light BVH traversal with PVS & visibility-guided pruning
// (WF_NEED_LAMPS). Depends on lt2_pt_wf_brdf.glsl.

#ifndef LT2_PT_WF_LIGHTS_BVH_GLSL
#define LT2_PT_WF_LIGHTS_BVH_GLSL

#include "lt2_pt_wf_brdf.glsl"

// Lightweight Light BVH subtree helper (available without WF_NEED_LAMPS
// so Stage 1C visibility feedback in lt2_pt_wf_di_vis.comp stays lean).
uint wf_lamp_bvh_subtree(uint lamp_idx)
{
    uint table_at = lt2_buffers[WF_BUF_LAMP_GRID].words[5u];
    if (table_at == 0u)
        return 0u;
    uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[table_at + (lamp_idx >> 2u)];
    return (word >> ((lamp_idx & 3u) * 8u)) & 63u;
}

#ifdef WF_NEED_LAMPS
// Conty & Kulla (2018) hierarchical Light BVH (stored in WF_BUF_LAMP_GRID when magic == WF_LAMP_BVH_MAGIC).
// Compact 32-byte (8-word) L1-resident nodes, 1 inversesqrt per child, strictly conservative upper bound (0 bias).
bool wf_lamp_bvh_ready(uint count)
{
    return count > 0u &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[0u] == WF_LAMP_BVH_MAGIC &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[1u] == count &&
        lt2_buffers[WF_BUF_LAMP_GRID].words[2u] > 0u;
}

vec3 wf_bvh_oct_decode(uint packed)
{
    vec2 e = unpackSnorm2x16(packed);
    vec3 v = vec3(e.x, e.y, 1.0 - abs(e.x) - abs(e.y));
    if (v.z < 0.0)
        v.xy = (1.0 - abs(v.yx)) * vec2(v.x >= 0.0 ? 1.0 : -1.0, v.y >= 0.0 ? 1.0 : -1.0);
    return normalize(v);
}

float wf_bvh_node_flux(uint node_idx)
{
    return uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS + 4u]);
}

vec3 wf_bvh_node_extents(uint node_idx, float fallback_r)
{
    uint at = lt2_buffers[WF_BUF_LAMP_GRID].words[7u];
    if (at == 0u)
        return vec3(fallback_r);
    uint ebase = at + node_idx * 2u;
    vec2 exy = unpackHalf2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[ebase + 0u]);
    vec2 ez0 = unpackHalf2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[ebase + 1u]);
    return vec3(exy.x, exy.y, ez0.x);
}

float wf_bvh_importance(uint node_idx, vec3 p, vec3 n, bool has_normal, out uint meta)
{
    uint base = WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS;
    vec4 cr = uintBitsToFloat(uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]));
    float flux = uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u]);
    meta = lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u];
    if (!(flux > 0.0))
        return 0.0;
    vec3 ext = wf_bvh_node_extents(node_idx, cr.w);
    vec3 v = cr.xyz - p;
    vec3 dv = max(abs(v) - ext, vec3(0.0));
    float d_box2 = dot(dv, dv);
    float inv_d2 = 1.0 / max(d_box2, 0.25);
    bool outside = d_box2 > 1.0e-12;
    float inv_d_box = outside ? inversesqrt(d_box2) : 0.0;

    // Strictly conservative AABB hyperplane upper bound on max_{x in AABB} dot(n, normalize(x - p)).
    float geo_n = 1.0;
    if (has_normal && outside)
    {
        float h_n = dot(n, v) + dot(abs(n), ext);
        float cos_n = h_n > 0.0 ? (h_n * inv_d_box) : 0.0;
        geo_n = clamp(cos_n, 0.04, 1.0);
    }

    float emit_att = 1.0;
    if ((meta & 0x40000000u) == 0u)
    {
        vec2 st = unpackSnorm2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u]);
        if (st.y > -0.99 && outside)
        {
            vec3 axis = wf_bvh_oct_decode(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u]);
            float h_e = dot(axis, -v) + dot(abs(axis), ext);
            float cos_axis;
            if (h_e >= 0.0)
                cos_axis = min(h_e * inv_d_box, 1.0);
            else
            {
                vec3 dv_max = abs(v) + ext;
                cos_axis = max(h_e * inversesqrt(max(dot(dv_max, dv_max), 1.0e-12)), -1.0);
            }
            float sin_a = sqrt(max(1.0 - cos_axis * cos_axis, 0.0));
            float cos_o = sqrt(max(1.0 - st.x * st.x, 0.0));
            float cos_max = (cos_axis >= cos_o) ? 1.0 : clamp(cos_axis * cos_o + sin_a * st.x, -1.0, 1.0);
            emit_att = cos_max <= st.y ? ((d_box2 <= 0.25) ? 0.01 : 0.0) : max(cos_max, 0.05);
        }
    }
    return flux * inv_d2 * geo_n * emit_att;
}

uvec2 wf_bvh_node_mask(uint node_idx)
{
    uint at = lt2_buffers[WF_BUF_LAMP_GRID].words[4u];
    if (at == 0u)
        return uvec2(0u);
    uint base = at + node_idx * 2u;
    return uvec2(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u]);
}

bool wf_bvh_node_cluster_visible(uint node_idx, uvec4 pvs0, uvec4 pvs1, uvec4 pvs2, uvec4 pvs3,
    uint cmasks_at, uint active_vecs)
{
    uint base = cmasks_at + node_idx * WF_LAMP_BVH_PVS_WORDS;
    uvec4 m0 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]);
    if (any(notEqual(m0 & pvs0, uvec4(0u))))
        return true;
    if (active_vecs <= 1u)
        return false;
    uvec4 m1 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u]);
    if (any(notEqual(m1 & pvs1, uvec4(0u))))
        return true;
    if (active_vecs <= 2u)
        return false;
    uvec4 m2 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 8u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 9u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 10u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 11u]);
    if (any(notEqual(m2 & pvs2, uvec4(0u))))
        return true;
    if (active_vecs <= 3u)
        return false;
    uvec4 m3 = uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 12u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 13u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 14u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 15u]);
    return any(notEqual(m3 & pvs3, uvec4(0u)));
}

uint wf_lamp_bvh_draw_vis(vec3 p, vec3 n, bool has_normal, uvec2 vis_mask, float u, out float pdf)
{
    uint node = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
    uint masks_at = (vis_mask.x != 0u || vis_mask.y != 0u) ? lt2_buffers[WF_BUF_LAMP_GRID].words[4u] : 0u;
    uint meta = lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node * WF_LAMP_BVH_NODE_WORDS + 7u];
    pdf = 1.0;
    for (int depth = 0; depth < 40; ++depth)
    {
        if ((meta & 0x80000000u) != 0u)
            return meta & 0x3FFFFFFFu;
        uint left = meta & 0x7FFFu;
        uint right = (meta >> 15u) & 0x7FFFu;
        uint meta_l, meta_r;
        float il = wf_bvh_importance(left, p, n, has_normal, meta_l);
        float ir = wf_bvh_importance(right, p, n, has_normal, meta_r);
        // Visibility-guided top-6-level pruning: focus 94% of sampling mass onto subtrees
        // verified visible in this 8x8 tile (pruning lamps behind closed blast doors & walls),
        // while keeping 6% defensive exploration so newly opened doors/moving rooms stay 100% unbiased.
        if (masks_at != 0u && depth < 6)
        {
            uvec2 ml = uvec2(
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + left * 2u + 0u],
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + left * 2u + 1u]);
            uvec2 mr = uvec2(
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + right * 2u + 0u],
                lt2_buffers[WF_BUF_LAMP_GRID].words[masks_at + right * 2u + 1u]);
            bool vl = ((ml.x & vis_mask.x) | (ml.y & vis_mask.y)) != 0u;
            bool vr = ((mr.x & vis_mask.x) | (mr.y & vis_mask.y)) != 0u;
            if (vl != vr)
            {
                if (!vl)
                    il *= 0.06;
                else
                    ir *= 0.06;
            }
        }
        float tot = il + ir;
        if (!(tot > 0.0))
        {
            il = wf_bvh_node_flux(left);
            ir = wf_bvh_node_flux(right);
            tot = il + ir;
            if (!(tot > 0.0))
            {
                il = 0.5;
                ir = 0.5;
                tot = 1.0;
            }
        }
        float pl = il / tot;
        if (u < pl)
        {
            u = clamp(u / max(pl, 1.0e-30), 0.0, 0.99999994);
            pdf *= pl;
            node = left;
            meta = meta_l;
        }
        else
        {
            float pr = 1.0 - pl;
            u = clamp((u - pl) / max(pr, 1.0e-30), 0.0, 0.99999994);
            pdf *= pr;
            node = right;
            meta = meta_r;
        }
    }
    pdf = 0.0;
    return LT2_BAKE_NO_LAMP;
}

uint wf_lamp_bvh_draw(vec3 p, vec3 n, bool has_normal, float u, out float pdf)
{
    return wf_lamp_bvh_draw_vis(p, n, has_normal, uvec2(0u), u, pdf);
}

// Conservative Minkowski-sum tight-AABB importance over a world-space ReGIR cell
// (center c, half-diagonal radius cell_r) for 100% unbiased omnidirectional cell pre-sampling.
float wf_bvh_importance_cell(uint node_idx, vec3 c, float cell_r, out uint meta)
{
    uint base = WF_LAMP_BVH_HEADER + node_idx * WF_LAMP_BVH_NODE_WORDS;
    vec4 cr = uintBitsToFloat(uvec4(
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 2u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[base + 3u]));
    float flux = uintBitsToFloat(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 4u]);
    meta = lt2_buffers[WF_BUF_LAMP_GRID].words[base + 7u];
    if (!(flux > 0.0))
        return 0.0;
    vec3 ext = wf_bvh_node_extents(node_idx, cr.w);
    vec3 v = cr.xyz - c;
    vec3 dv = max(abs(v) - ext, vec3(0.0));
    float d_box2 = dot(dv, dv);
    // Preserve near-field 1/d^2 contrast for lights inside or touching the cell:
    // subtracting the full cell half-diagonal collapsed every light within cell_r to the
    // same floor so large corridor lights starved close-range ceiling fixtures.
    float half_cell = cell_r * 0.57735027;
    vec3 dv_cell = max(abs(v) - ext - vec3(half_cell), vec3(0.0));
    float d_cell2 = dot(dv_cell, dv_cell);
    float d_min = sqrt(d_cell2);
    float d2_eff = max(d_cell2, 0.25 * d_box2);
    float inv_d2 = 1.0 / max(d2_eff, 0.0625);

    float emit_att = 1.0;
    if ((meta & 0x40000000u) == 0u)
    {
        vec2 st = unpackSnorm2x16(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 6u]);
        if (st.y > -0.99 && d_min > 1.0e-6)
        {
            vec3 axis = wf_bvh_oct_decode(lt2_buffers[WF_BUF_LAMP_GRID].words[base + 5u]);
            float h_e = dot(axis, -v) + dot(abs(axis), ext) + cell_r;
            float cos_axis;
            if (h_e >= 0.0)
                cos_axis = min(h_e / d_min, 1.0);
            else
            {
                vec3 dv_max = abs(v) + ext;
                float d_max = sqrt(max(dot(dv_max, dv_max), 1.0e-12)) + cell_r;
                cos_axis = max(h_e / d_max, -1.0);
            }
            float sin_a = sqrt(max(1.0 - cos_axis * cos_axis, 0.0));
            float cos_o = sqrt(max(1.0 - st.x * st.x, 0.0));
            float cos_max = (cos_axis >= cos_o) ? 1.0 : clamp(cos_axis * cos_o + sin_a * st.x, -1.0, 1.0);
            emit_att = cos_max <= st.y ? ((d_min <= 0.5) ? 0.02 : 0.0) : max(cos_max, 0.05);
        }
    }
    return flux * inv_d2 * emit_att;
}

uint wf_lamp_bvh_draw_cell_vis(vec3 c, float cell_r,
    uvec4 cell_pvs0, uvec4 cell_pvs1, uvec4 cell_pvs2, uvec4 cell_pvs3, uint active_pvs_vecs,
    uvec2 vis_mask, uvec2 occ_mask, float u, out float pdf)
{
    uint node = lt2_buffers[WF_BUF_LAMP_GRID].words[3u];
    uint meta = lt2_buffers[WF_BUF_LAMP_GRID].words[WF_LAMP_BVH_HEADER + node * WF_LAMP_BVH_NODE_WORDS + 7u];
    uint masks_at = lt2_buffers[WF_BUF_LAMP_GRID].words[4u];
    uint cmasks_at = lt2_buffers[WF_BUF_LAMP_GRID].words[6u];
    uvec4 pvs_and = cell_pvs0;
    if (active_pvs_vecs >= 2u)
        pvs_and &= cell_pvs1;
    if (active_pvs_vecs >= 3u)
        pvs_and &= cell_pvs2;
    if (active_pvs_vecs >= 4u)
        pvs_and &= cell_pvs3;
    bool have_pvs = cmasks_at != 0u && any(notEqual(pvs_and, uvec4(0xFFFFFFFFu)));
    bool has_vis = (vis_mask.x | vis_mask.y) != 0u;
    bool have_fb = masks_at != 0u && has_vis;
    int vis_nudges = 0;
    pdf = 1.0;
    for (int depth = 0; depth < 40; ++depth)
    {
        if ((meta & 0x80000000u) != 0u)
            return meta & 0x3FFFFFFFu;
        uint left = meta & 0x7FFFu;
        uint right = (meta >> 15u) & 0x7FFFu;
        uint meta_l, meta_r;
        float il = wf_bvh_importance_cell(left, c, cell_r, meta_l);
        float ir = wf_bvh_importance_cell(right, c, cell_r, meta_r);
        // Frame-0 exact structural 512-bit PVS culling (100% unbiased: cell_pvs is the
        // conservative union of PVS of all clusters overlapping the cell AABB).
        bool pvs_l = true;
        bool pvs_r = true;
        if (have_pvs)
        {
            pvs_l = wf_bvh_node_cluster_visible(left, cell_pvs0, cell_pvs1, cell_pvs2, cell_pvs3,
                cmasks_at, active_pvs_vecs);
            pvs_r = wf_bvh_node_cluster_visible(right, cell_pvs0, cell_pvs1, cell_pvs2, cell_pvs3,
                cmasks_at, active_pvs_vecs);
            if (pvs_l != pvs_r)
            {
                if (!pvs_l)
                    il = 0.0;
                else
                    ir = 0.0;
            }
        }
        // Online positive visibility preference: up to 2 splits (depth < 6, 0.35x each -> ~8x
        // preference for verified-visible subtrees with 12% defensive exploration).
        // Per-cell occ_mask suppression stays removed to prevent limit-cycle oscillation.
        if (have_fb && vis_nudges < 2 && depth < 6 && il > 0.0 && ir > 0.0)
        {
            uvec2 ml = wf_bvh_node_mask(left);
            uvec2 mr = wf_bvh_node_mask(right);
            bool vl = ((ml.x & vis_mask.x) | (ml.y & vis_mask.y)) != 0u;
            bool vr = ((mr.x & vis_mask.x) | (mr.y & vis_mask.y)) != 0u;
            if (vl != vr)
            {
                if (vl)
                    ir *= 0.35;
                else
                    il *= 0.35;
                vis_nudges++;
            }
        }
        float tot = il + ir;
        if (!(tot > 0.0))
        {
            il = wf_bvh_node_flux(left);
            ir = wf_bvh_node_flux(right);
            if (have_pvs && pvs_l != pvs_r)
            {
                if (!pvs_l)
                    il = 0.0;
                else
                    ir = 0.0;
            }
            tot = il + ir;
            if (!(tot > 0.0))
            {
                il = (have_pvs && !pvs_l && pvs_r) ? 0.0 : 0.5;
                ir = (have_pvs && !pvs_r && pvs_l) ? 0.0 : 0.5;
                tot = il + ir;
                if (!(tot > 0.0))
                {
                    il = 0.5;
                    ir = 0.5;
                    tot = 1.0;
                }
            }
        }
        float pl = il / tot;
        if (ir == 0.0 || (il > 0.0 && u < pl))
        {
            u = clamp(u / max(pl, 1.0e-30), 0.0, 0.99999994);
            pdf *= pl;
            node = left;
            meta = meta_l;
        }
        else
        {
            float pr = 1.0 - pl;
            u = clamp((u - pl) / max(pr, 1.0e-30), 0.0, 0.99999994);
            pdf *= pr;
            node = right;
            meta = meta_r;
        }
    }
    pdf = 0.0;
    return LT2_BAKE_NO_LAMP;
}

uint wf_lamp_bvh_draw_cell(vec3 c, float cell_r, float u, out float pdf)
{
    return wf_lamp_bvh_draw_cell_vis(c, cell_r,
        uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), uvec4(0xFFFFFFFFu), 1u,
        uvec2(0u), uvec2(0u), u, pdf);
}
#endif // WF_NEED_LAMPS

#endif // LT2_PT_WF_LIGHTS_BVH_GLSL
