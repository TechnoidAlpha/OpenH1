// Shared 36-byte payload for the true multi-stage NVIDIA Hardware SER bounce pipeline:
//   lt2_pt_ser_bounce.rgen -> lt2_pt_ser_anyhit.rahit / lt2_pt_ser_bsp.rchit / lt2_pt_ser_model.rchit
#ifndef LT2_PT_SER_PAYLOAD_GLSL
#define LT2_PT_SER_PAYLOAD_GLSL

struct SerPayload
{
    uint ray_idx;
    uint packed_flags;
    uint seed_h;
    uvec3 wt_th;       // packHalf2x16(weight.rg), packHalf2x16(weight.b, through.r), packHalf2x16(through.gb)
    float cone_x;
    float cone_y;
    float nearest_glass;
};

uvec3 ser_pack_wt_th(vec3 weight, vec3 through)
{
    vec3 w = clamp(weight, vec3(0.0), vec3(65504.0));
    vec3 t = clamp(through, vec3(0.0), vec3(65504.0));
    return uvec3(
        packHalf2x16(w.rg),
        packHalf2x16(vec2(w.b, t.r)),
        packHalf2x16(t.gb));
}

void ser_unpack_wt_th(uvec3 p, out vec3 weight, out vec3 through)
{
    vec2 a = unpackHalf2x16(p.x);
    vec2 b = unpackHalf2x16(p.y);
    vec2 c = unpackHalf2x16(p.z);
    weight = vec3(a.x, a.y, b.x);
    through = vec3(b.y, c.x, c.y);
}

#endif
