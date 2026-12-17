// LT2_VISBUF_OPAQUE.FRAG
//
// Wave 3A: Pure-opaque Hardware Early-Z VisBuf fragment shader for Stream 0 (World Opaque BSP,
// CW backface cull) and Stream 1 (World Opaque Models, CCW backface cull). Zero discard, zero
// texture fetches, zero SSBO reads -> full Hardware Early-Z / HiZ throughput.

#version 460

layout(early_fragment_tests) in;

layout(location = 0) flat in uint v_instance;
layout(location = 1) flat in uint v_prim_id;

layout(location = 0) out uvec2 out_vis;

void main()
{
    out_vis = uvec2(v_instance, v_prim_id);
}
