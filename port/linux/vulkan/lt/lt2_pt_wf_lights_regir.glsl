// LT2_PT_WF_LIGHTS_REGIR.GLSL
//
// Wavefront path tracer ReGIR cell sub-module (3d/4): lightweight world-space cascaded
// ReGIR cell ID helper (available without WF_NEED_LAMPS for Stage 1C visibility feedback)
// and tangent-plane jittered cell lookup (WF_NEED_LAMPS). Depends on lt2_pt_wf_brdf.glsl.

#ifndef LT2_PT_WF_LIGHTS_REGIR_GLSL
#define LT2_PT_WF_LIGHTS_REGIR_GLSL

#include "lt2_pt_wf_brdf.glsl"

// Lightweight ReGIR cell ID helper (available without WF_NEED_LAMPS
// so Stage 1C visibility feedback in lt2_pt_wf_di_vis.comp stays lean).
uint wf_regir_cell_id(vec3 p, vec3 face, out bool ok)
{
    ok = false;
    if (lt2_buffers[WF_BUF_REGIR].words[3u] != WF_REGIR_MAGIC)
        return 0u;
    vec3 p_safe = p + face * 0.20;
    vec3 c0_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[0u],
        lt2_buffers[WF_BUF_REGIR].words[1u],
        lt2_buffers[WF_BUF_REGIR].words[2u]));
    vec3 f0 = (p_safe - c0_origin) * (1.0 / WF_REGIR_C0_CELL);
    if (all(greaterThanEqual(f0, vec3(0.0))) && all(lessThan(f0, vec3(16.0, 16.0, 8.0))))
    {
        uvec3 c = uvec3(f0);
        ok = true;
        return c.x | (c.y << 4u) | (c.z << 8u);
    }
    vec3 c1_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[4u],
        lt2_buffers[WF_BUF_REGIR].words[5u],
        lt2_buffers[WF_BUF_REGIR].words[6u]));
    vec3 f1 = (p_safe - c1_origin) * (1.0 / WF_REGIR_C1_CELL);
    if (all(greaterThanEqual(f1, vec3(0.0))) && all(lessThan(f1, vec3(16.0, 16.0, 8.0))))
    {
        uvec3 c = uvec3(f1);
        ok = true;
        return WF_REGIR_CELLS_PER_CASCADE + (c.x | (c.y << 4u) | (c.z << 8u));
    }
    return 0u;
}

#ifdef WF_NEED_LAMPS
bool wf_regir_cell_lookup_ex(vec3 p, vec3 face, vec2 u_jit, uint count, out uint cell_base, out bool is_c0)
{
    cell_base = 0u;
    is_c0 = false;
    if (lt2_buffers[WF_BUF_REGIR].words[3u] != WF_REGIR_MAGIC ||
        lt2_buffers[WF_BUF_REGIR].words[7u] != count)
        return false;
    vec3 p_safe = p + face * 0.20;
    vec3 c0_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[0u],
        lt2_buffers[WF_BUF_REGIR].words[1u],
        lt2_buffers[WF_BUF_REGIR].words[2u]));
    vec3 f0 = (p_safe - c0_origin) * (1.0 / WF_REGIR_C0_CELL);
    if (all(greaterThanEqual(f0, vec3(0.0))) && all(lessThan(f0, vec3(16.0, 16.0, 8.0))))
    {
        // Tangent-plane jitter (orthogonal to face) erases cell boundaries without crossing walls.
        vec3 t1 = abs(face.z) < 0.9 ? normalize(cross(face, vec3(0.0, 0.0, 1.0)))
                                    : normalize(cross(face, vec3(1.0, 0.0, 0.0)));
        vec3 t2 = cross(face, t1);
        vec3 j = (t1 * (u_jit.x - 0.5) + t2 * (u_jit.y - 0.5)) * (0.35 * WF_REGIR_C0_CELL);
        vec3 fj = clamp((p_safe + j - c0_origin) * (1.0 / WF_REGIR_C0_CELL), vec3(0.0), vec3(15.999, 15.999, 7.999));
        uvec3 c = uvec3(fj);
        uint cid = c.x | (c.y << 4u) | (c.z << 8u);
        cell_base = WF_REGIR_HEADER + cid * WF_REGIR_SLOTS;
        is_c0 = true;
        return true;
    }
    vec3 c1_origin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_REGIR].words[4u],
        lt2_buffers[WF_BUF_REGIR].words[5u],
        lt2_buffers[WF_BUF_REGIR].words[6u]));
    vec3 f1 = (p_safe - c1_origin) * (1.0 / WF_REGIR_C1_CELL);
    if (all(greaterThanEqual(f1, vec3(0.0))) && all(lessThan(f1, vec3(16.0, 16.0, 8.0))))
    {
        vec3 t1 = abs(face.z) < 0.9 ? normalize(cross(face, vec3(0.0, 0.0, 1.0)))
                                    : normalize(cross(face, vec3(1.0, 0.0, 0.0)));
        vec3 t2 = cross(face, t1);
        vec3 j = (t1 * (u_jit.x - 0.5) + t2 * (u_jit.y - 0.5)) * (0.35 * WF_REGIR_C1_CELL);
        vec3 fj = clamp((p_safe + j - c1_origin) * (1.0 / WF_REGIR_C1_CELL), vec3(0.0), vec3(15.999, 15.999, 7.999));
        uvec3 c = uvec3(fj);
        uint cid = WF_REGIR_CELLS_PER_CASCADE + (c.x | (c.y << 4u) | (c.z << 8u));
        cell_base = WF_REGIR_HEADER + cid * WF_REGIR_SLOTS;
        return true;
    }
    return false;
}

bool wf_regir_cell_lookup(vec3 p, vec3 face, vec2 u_jit, uint count, out uint cell_base)
{
    bool unused_c0;
    return wf_regir_cell_lookup_ex(p, face, u_jit, count, cell_base, unused_c0);
}
#endif // WF_NEED_LAMPS

#endif // LT2_PT_WF_LIGHTS_REGIR_GLSL
