// LT2_PT_WF_LIGHTS_GRID.GLSL
//
// Wavefront path tracer lamp grid & near-list sub-module (3b/4): static lamp buffer
// accessors, per-triangle near-list CDF lookup/draw, and world-space 3D lamp grid
// (cascade-0 + coarse grid, Vose alias table & legacy CDF; WF_NEED_LAMPS).
// Depends on lt2_pt_wf_brdf.glsl.

#ifndef LT2_PT_WF_LIGHTS_GRID_GLSL
#define LT2_PT_WF_LIGHTS_GRID_GLSL

#include "lt2_pt_wf_brdf.glsl"

#ifdef WF_NEED_LAMPS
uint wf_lamp_word(uint at)
{
    return lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at];
}

float wf_lamp_float(uint at)
{
    return uintBitsToFloat(lt2_buffers[LT2_BAKE_LAMPS_BUFFER].words[at]);
}

vec4 wf_lamp_vec4(uint at)
{
    return vec4(wf_lamp_float(at), wf_lamp_float(at + 1u), wf_lamp_float(at + 2u), wf_lamp_float(at + 3u));
}

bool wf_hot_lamps_ready()
{
    return lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[1u] == LT2_HOT_LAMP_MAGIC;
}

uvec4 wf_hot_lamp_uvec4(uint at)
{
    return uvec4(
        lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[at + 0u],
        lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[at + 1u],
        lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[at + 2u],
        lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[at + 3u]);
}

uint wf_hot_lamp_kind(uint k)
{
    if (wf_hot_lamps_ready())
        return lt2_buffers[LT2_BUFFER_HOT_LAMPS].words[LT2_HOT_LAMP_HEADER_WORDS + (k << 3u) + 3u];
    return wf_lamp_word(LT2_BAKE_LAMPS_AT + (k << 4u) + 3u);
}

uint wf_near_at(uint count)
{
    return LT2_BAKE_LAMPS_AT + count * 18u;
}

bool wf_near_list(uint triangle, uint count, out uint at)
{
    at = 0u;
    if (triangle == LT2_BAKE_NO_TRIANGLE || triangle >= table.words[LT2_BAKE_HEADER + 2u])
        return false;
    at = wf_near_at(count) + triangle * LT2_BAKE_NEAR;
    return (wf_lamp_word(at + LT2_BAKE_NEAR - 1u) >> 16) == 65535u;
}

float wf_near_chance(uint at, uint k)
{
    uint below = 0u;
    for (uint m = 0u; m < LT2_BAKE_NEAR; m++)
    {
        uint word = wf_lamp_word(at + m), upto = word >> 16;
        if ((word & 0xFFFFu) == k)
            return float(upto - below) * (1.0 / 65535.0);
        below = upto;
    }
    return 0.0;
}

uint wf_near_draw(uint at, float u, out float chance)
{
    uint scaled = min(uint(u * 65535.0), 65534u);
    uint slot = 0u;
    for (uint half_step = LT2_BAKE_NEAR / 2u; half_step > 0u; half_step >>= 1u)
    {
        uint upper = wf_lamp_word(at + slot + half_step - 1u) >> 16;
        if (upper <= scaled)
            slot += half_step;
    }
    uint word = wf_lamp_word(at + slot);
    uint lower = slot > 0u ? wf_lamp_word(at + slot - 1u) >> 16 : 0u;
    chance = float((word >> 16) - lower) * (1.0 / 65535.0);
    return word & 0xFFFFu;
}

bool wf_grid_near_list(vec3 p, uint count, out uint at)
{
    at = 0u;
    if (count == 0u)
        return false;
    bool vose = (own.seed.w & WF_FLAG_LIGHT_CDF) != 0u;
    uint want_count = vose ? (count | WF_LAMP_GRID_VOSE_FLAG) : count;
    uint stride = vose ? WF_LAMP_GRID_STRIDE : WF_LAMP_GRID_NEAR;
    uint c0_base = vose ? WF_LAMP_GRID_C0_BASE : WF_LAMP_GRID_C0_BASE_LEGACY;
    uint w15 = lt2_buffers[WF_BUF_LAMP_GRID].words[15u];
    if ((w15 & ~WF_LAMP_GRID_C0_SLOT_FLAG) == want_count)
    {
        uint c0_slot = (w15 & WF_LAMP_GRID_C0_SLOT_FLAG) != 0u ? 1u : 0u;
        vec3 c0_min = uintBitsToFloat(uvec3(
            lt2_buffers[WF_BUF_LAMP_GRID].words[12u],
            lt2_buffers[WF_BUF_LAMP_GRID].words[13u],
            lt2_buffers[WF_BUF_LAMP_GRID].words[14u]));
        ivec3 c0 = ivec3(floor((p - c0_min) * WF_LAMP_GRID_C0_INV));
        if (c0.x >= 0 && c0.x < int(WF_LAMP_GRID_C0_X) && c0.y >= 0 && c0.y < int(WF_LAMP_GRID_C0_Y) &&
            c0.z >= 0 && c0.z < int(WF_LAMP_GRID_C0_Z))
        {
            uint cell0 = uint(c0.x) + uint(c0.y) * WF_LAMP_GRID_C0_X +
                uint(c0.z) * (WF_LAMP_GRID_C0_X * WF_LAMP_GRID_C0_Y);
            uint at0 = c0_base + (c0_slot * WF_LAMP_GRID_C0_CELLS + cell0) * stride;
            bool valid0 = vose
                ? ((lt2_buffers[WF_BUF_LAMP_GRID].words[at0] & 0xFFFFu) != 0xFFFFu)
                : ((lt2_buffers[WF_BUF_LAMP_GRID].words[at0 + WF_LAMP_GRID_NEAR - 1u] >> 16u) == 65535u);
            if (valid0)
            {
                at = at0;
                return true;
            }
        }
    }
    if (lt2_buffers[WF_BUF_LAMP_GRID].words[3u] != want_count)
        return false;
    vec3 gmin = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_LAMP_GRID].words[0u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[1u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[2u]));
    vec3 inv_cell = uintBitsToFloat(uvec3(
        lt2_buffers[WF_BUF_LAMP_GRID].words[4u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[5u],
        lt2_buffers[WF_BUF_LAMP_GRID].words[6u]));
    ivec3 c = ivec3(floor((p - gmin) * inv_cell));
    if (c.x < 0 || c.x >= int(WF_LAMP_GRID_X) || c.y < 0 || c.y >= int(WF_LAMP_GRID_Y) ||
        c.z < 0 || c.z >= int(WF_LAMP_GRID_Z))
        return false;
    uint cell = uint(c.x) + uint(c.y) * WF_LAMP_GRID_X + uint(c.z) * (WF_LAMP_GRID_X * WF_LAMP_GRID_Y);
    at = WF_LAMP_GRID_HEADER + cell * stride;
    return vose
        ? ((lt2_buffers[WF_BUF_LAMP_GRID].words[at] & 0xFFFFu) != 0xFFFFu)
        : ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + WF_LAMP_GRID_NEAR - 1u] >> 16u) == 65535u);
}

float wf_grid_near_chance(uint at, uint k)
{
    if ((own.seed.w & WF_FLAG_LIGHT_CDF) != 0u)
    {
        uint w0 = lt2_buffers[WF_BUF_LAMP_GRID].words[at];
        uint id0 = w0 & 0xFFFFu;
        if (k < id0 || id0 == 0xFFFFu)
            return 0.0;
        if (k == id0)
            return float(w0 >> 16u) * (1.0 / 65535.0);
        uint lo = 0u;
        for (uint step = 16u; step > 0u; step >>= 1u)
        {
            uint probe = lo + step;
            if ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + probe] & 0xFFFFu) <= k)
                lo = probe;
        }
        uint w = lt2_buffers[WF_BUF_LAMP_GRID].words[at + lo];
        return ((w & 0xFFFFu) == k) ? (float(w >> 16u) * (1.0 / 65535.0)) : 0.0;
    }
    uint below = 0u;
    for (uint m = 0u; m < WF_LAMP_GRID_NEAR; m++)
    {
        uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[at + m], upto = word >> 16u;
        if ((word & 0xFFFFu) == k)
            return float(upto - below) * (1.0 / 65535.0);
        below = upto;
    }
    return 0.0;
}

uint wf_grid_near_draw(uint at, float u, out float chance)
{
    if ((own.seed.w & WF_FLAG_LIGHT_CDF) != 0u)
    {
        float su = u * 32.0;
        uint bucket = min(uint(su), 31u);
        float u_rem = su - float(bucket);
        uint aword = lt2_buffers[WF_BUF_LAMP_GRID].words[at + WF_LAMP_GRID_NEAR + bucket];
        float prob = float(aword >> 16u) * (1.0 / 65535.0);
        uint slot = (u_rem < prob) ? bucket : (aword & 0x1Fu);
        uint lword = lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot];
        chance = float(lword >> 16u) * (1.0 / 65535.0);
        return lword & 0xFFFFu;
    }
    uint scaled = min(uint(u * 65535.0), 65534u);
    uint slot = 0u;
    for (uint half_step = WF_LAMP_GRID_NEAR / 2u; half_step > 0u; half_step >>= 1u)
        if ((lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot + half_step - 1u] >> 16u) <= scaled)
            slot += half_step;
    uint word = lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot];
    uint below = slot > 0u ? (lt2_buffers[WF_BUF_LAMP_GRID].words[at + slot - 1u] >> 16u) : 0u;
    chance = float((word >> 16u) - below) * (1.0 / 65535.0);
    return word & 0xFFFFu;
}
#endif // WF_NEED_LAMPS

#endif // LT2_PT_WF_LIGHTS_GRID_GLSL
