// Shared 52-byte payload for the true 2-bounce multi-stage NVIDIA Hardware SER pipeline:
//   lt2_pt_ser_bounce.rgen -> lt2_pt_ser_anyhit.rahit / lt2_pt_ser_bsp.rchit / lt2_pt_ser_model.rchit
#ifndef LT2_PT_SER_PAYLOAD_GLSL
#define LT2_PT_SER_PAYLOAD_GLSL

// Confirmed free bits in own.seed.w (bits 0..24 WF_FLAG_*, bits 25..27 PT_FLAG_*, bit 29 WF_FLAG_AREA_MRP):
#define SER_OWN_FLAG_BOUNCE2          (1u << 28u) // legacy full diffuse+glossy 2-bounce SER (HALO_PT_SER_BOUNCE2=1)
#define SER_OWN_FLAG_SPEC_MULTIBOUNCE (1u << 30u) // Wave 17A: roughness-gated (<0.25) specular/glossy 2nd bounce (HALO_PT_SPEC_MULTIBOUNCE)

// ser_flags bit layout:
//   bits  0..6  : bounce-2 control & x2 glossy flags
//   bits  8..15 : quantized 8-bit hit-1 x2 roughness (0..255, when B2_DEFER_INIT)
//   bits 16..31 : packed oct16 hit-1 geometric face normal (when B2_DEFER_INIT or B2_SHARC_ACC)
#define SER_PAY_FLAG_BOUNCE2_NEXT  (1u << 0u) // b1 rchit -> rgen: trace Hardware SER bounce-2 ray
#define SER_PAY_FLAG_IS_BOUNCE2    (1u << 1u) // rgen -> b2 rchit: this invocation is bounce 2
#define SER_PAY_FLAG_B2_GLOSSY     (1u << 2u) // bounce-2 ray sampled from glossy GGX lobe (else diffuse)
#define SER_PAY_FLAG_B2_DELTA      (1u << 3u) // bounce-2 ray is mirror/delta glossy
#define SER_PAY_FLAG_B2_DEFER_INIT (1u << 4u) // b1 deferred GI/Spec init write to rgen after bounce 2
#define SER_PAY_FLAG_B2_SHARC_ACC  (1u << 5u) // rgen accumulates hit1_sharc + b2_diffuse into SHaRC
#define SER_PAY_FLAG_X2_GLOSSY     (1u << 6u) // Wave 18B: hit-1 x2 has smooth glossy lobe (r < 0.35)
#define SER_PAY_X2_ROUGH_SHIFT     8u         // Wave 18B: bits 8..15 hold 8-bit x2 roughness for ReSTIR PT
#define SER_PAY_FLAG_SHARC_REFRESH (1u << 16u) // Bounce-1 input-only flag: rgen -> rchit silent SHaRC refresh probe

struct SerPayload
{
    uint ray_idx;
    uint packed_flags;
    uint seed_h;
    uvec3 wt_th;       // packHalf2x16(a.rg), packHalf2x16(a.b, b.r), packHalf2x16(b.gb)
    uint cone_xy;      // packHalf2x16(vec2(cone_x, cone_y))
    float nearest_glass; // anyhit out during trace; b1->rgen rgb9e5 sharc_rad1 when DEFER_INIT/SHARC_ACC
    uint ser_flags;      // SER_PAY_FLAG_* in [0..15], optional oct16 hit-1 face normal in [16..31]
    vec3 b2_origin;      // b1->rgen bounce-2 origin; b2->rgen hit2_rad * h2_through when DEFER/SHARC
    uint b2_dir_oct;     // b1->rgen octahedral snorm16x2 bounce-2 direction
};

uint ser_pack_cone(float cone_x, float cone_y)
{
    return packHalf2x16(clamp(vec2(cone_x, cone_y), vec2(0.0), vec2(65504.0)));
}

vec2 ser_unpack_cone(uint p)
{
    return unpackHalf2x16(p);
}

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
