// Shared by the camera, secondary hits and reconstruction guides. A model's
// mirror lookup can already have blur and a tint baked into the original cube.
#ifndef HIT_EVALS
#define HIT_EVALS (4096u * 4u + 4096u * 16u)
#endif
#ifndef EVAL_CLASS_ENVIRONMENT
#define EVAL_CLASS_ENVIRONMENT 1u
#endif
#ifndef EVAL_CLASS_MODEL
#define EVAL_CLASS_MODEL 2u
#endif
#ifndef EVAL_BUMP_IS_SPECULAR_MASK
#define EVAL_BUMP_IS_SPECULAR_MASK (1u << 11)
#endif
#ifndef EVAL_SPECULAR_EXTRA_SHINY
#define EVAL_SPECULAR_EXTRA_SHINY (1u << 17)
#endif
#ifndef EVAL_REFLECTION
#define EVAL_REFLECTION (1u << 19)
#endif
#ifndef EVAL_DYNAMIC_MIRROR
#define EVAL_DYNAMIC_MIRROR (1u << 21)
#endif

#include "pt_finish.glsl"

float pt_guide_coverage(uvec4 guide)
{
    float gamma = float(guide.y & 1023u) * (1.0 / 1023.0);
    return (guide.y & (1u << 30u)) != 0u ? gamma * gamma : 1.0;
}

float pt_roughness(uint material, float roughness, bool authored, float coverage)
{
    bool is_model = false;
    bool has_refl = false;
    float cube_r = 0.0;
    float env_extra_a2 = 0.0;
    float curated = -1.0;
    uint pbr_flags = 0u;
    if (material < LT2_MATERIALS_MOST)
    {
        pbr_flags = LT2_PBR_WORD(material, 1u);
        if ((pbr_flags & LT2_PBR_FLAG_HAS_CURATED_ROUGH) != 0u)
            curated = unpackHalf2x16(LT2_PBR_WORD(material, 11u)).x;
        if ((pbr_flags & LT2_PBR_FLAG_VALID) != 0u)
        {
            uint domain = LT2_PBR_WORD(material, 0u) & LT2_PBR_HDR_DOMAIN_MASK;
            float base_r = unpackHalf2x16(LT2_PBR_WORD(material, 8u)).y;
            if (domain == LT2_PBR_DOMAIN_SOSO || domain == LT2_PBR_DOMAIN_SENV_ON_MODEL)
            {
                is_model = true;
                has_refl = base_r < 0.5;
                cube_r = unpackHalf2x16(LT2_PBR_WORD(material, 10u)).y;
            }
            else if (domain == LT2_PBR_DOMAIN_SENV && curated >= 0.0 && !authored &&
                (pbr_flags & (LT2_PBR_FLAG_IS_DYNAMIC_MIRROR | LT2_PBR_FLAG_BUMP_IS_SPEC_MASK)) == 0u &&
                base_r < 0.999)
            {
                // Recover mipmap Toksvig bump variance (2 * bump_variance in GGX alpha^2 = r^4 space)
                // from canonical base_roughness so curated materials.toml roughness preserves
                // mipmap normal filtering on distant/minified bump maps while staying crisp up close.
                float base_r2 = base_r * base_r;
                float base_a2 = base_r2 * base_r2;
                float base_rq = base_r > 0.0 ? floor(base_r * 255.0 + 0.5) * (1.0 / 255.0) : 0.0;
                float base_rq2 = base_rq * base_rq;
                float base_a2_q = max(base_a2, base_rq2 * base_rq2);
                float r2 = clamp(roughness, 0.0, 1.0);
                r2 *= r2;
                env_extra_a2 = max(r2 * r2 - base_a2_q, 0.0);
            }
        }
        else
        {
            uint at = HIT_EVALS + material * 32u;
            uint bits = table.words[at + 1u];
            uint cls = bits & 15u;
            if (cls == EVAL_CLASS_MODEL)
            {
                is_model = true;
                has_refl = max(uintBitsToFloat(table.words[at + 24u]), uintBitsToFloat(table.words[at + 25u])) > 0.0;
                uint cube = table.words[at + 8u];
                if (cube > 0u && cube < HIT_TEXTURES)
                    cube_r = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT + 1].words[cube]);
            }
            else if (cls == EVAL_CLASS_ENVIRONMENT && (bits & (EVAL_DYNAMIC_MIRROR | EVAL_BUMP_IS_SPECULAR_MASK)) == 0u)
            {
                // Recover mipmap Toksvig bump variance (2 * bump_variance in GGX alpha^2 = r^4 space)
                // embedded in environment_roughness() so curated materials.toml roughness preserves
                // mipmap normal filtering on distant/minified bump maps while staying crisp up close.
                bool has_spec_hi = uintBitsToFloat(table.words[at + 24u]) > 0.0;
                if (has_spec_hi || (bits & EVAL_REFLECTION) != 0u)
                {
                    float base_a2 = has_spec_hi
                        ? ((bits & EVAL_SPECULAR_EXTRA_SHINY) != 0u ? (2.0 / 130.0) : (2.0 / 34.0))
                        : 0.0;
                    // Account for 8-bit G-buffer quantization of base_r so un-minified surfaces keep exact curated r.
                    float base_rq = base_a2 > 0.0 ? floor(sqrt(sqrt(base_a2)) * 255.0 + 0.5) * (1.0 / 255.0) : 0.0;
                    float base_a2_q = max(base_a2, (base_rq * base_rq) * (base_rq * base_rq));
                    float r2 = clamp(roughness, 0.0, 1.0);
                    r2 *= r2;
                    env_extra_a2 = max(r2 * r2 - base_a2_q, 0.0);
                }
            }
        }
    }
    if (authored)
    {
        float base_r = cube_r > 0.0 ? clamp(cube_r * 0.50, 0.06, 0.24) : 0.12;
        float r_orm = min(roughness * 2.0, 1.0);
        roughness = clamp(sqrt(base_r * base_r + r_orm * r_orm * 0.55), 0.06, 0.95);
        if (curated >= 0.0)
            return clamp(curated + (roughness - 0.42) * 0.45, max(curated * 0.72, 0.06), 0.95);
        return clamp(roughness, 0.0, 1.0);
    }
    if (is_model && roughness > 0.002 && roughness < 0.998)
    {
        if (curated >= 0.0)
        {
            if (has_refl)
            {
                float delta = roughness - 0.28;
                float scale = mix(1.0, 0.45, smoothstep(0.45, 0.80, curated));
                float satin_r = clamp(curated + delta * scale, max(curated * 0.78, 0.08), 0.92);
                // Preserve smooth mirror/visor sub-materials encoded via Halo's multipurpose mask
                // (e.g. Master Chief's visor inside cyborg armor) instead of clamping to satin.
                float mirror_w = smoothstep(0.22, 0.10, roughness);
                return mix(satin_r, clamp(roughness, 0.04, satin_r), mirror_w);
            }
            float delta = roughness - 0.76;
            return clamp(curated + delta, max(curated * 0.82, 0.08), 0.96);
        }
        return clamp(roughness, 0.0, 1.0);
    }
    if (roughness == 0.0 && cube_r > 0.0)
        roughness = cube_r;
    if (curated >= 0.0)
    {
        uint finish_flags = (pbr_flags & LT2_PBR_FLAG_HAS_SPEC_TINT) == 0u ? LT2_PBR_WORD(material, 14u) : 0u;
        float c = pt_finish(finish_flags, clamp(curated, 0.0, 1.0), is_model ? 1.0 : coverage);
        if (env_extra_a2 > 0.0)
        {
            float c2 = c * c;
            return clamp(sqrt(sqrt(c2 * c2 + env_extra_a2)), 0.0, 1.0);
        }
        return c;
    }
    return clamp(roughness, 0.0, 1.0);
}

void pt_cube_tint(uint material, inout vec3 f0, inout vec3 f90)
{
    if (material >= LT2_MATERIALS_MOST)
        return;
    uint pbr_flags = LT2_PBR_WORD(material, 1u);
    uint packed_ct = 0u;
    if ((pbr_flags & LT2_PBR_FLAG_VALID) != 0u)
    {
        if ((pbr_flags & LT2_PBR_FLAG_HAS_CUBE_TINT) == 0u)
            return;
        packed_ct = LT2_PBR_WORD(material, 15u);
    }
    else
    {
        uint ev_at = HIT_EVALS + material * 32u;
        uint cube = table.words[ev_at + 8u];
        if ((table.words[ev_at + 1u] & 15u) != EVAL_CLASS_MODEL || cube == 0u || cube >= HIT_TEXTURES)
            return;
        packed_ct = lt2_buffers[LT2_BUFFER_OWN_REFLECT + 1].words[HIT_TEXTURES + cube];
    }
    vec4 ct = unpackUnorm4x8(packed_ct);
    if (ct.a > 0.0)
    {
        vec3 refl = max(f0, f90);
        float r_mx = max(refl.r, max(refl.g, refl.b));
        float r_mn = min(refl.r, min(refl.g, refl.b));
        float existing_sat = r_mx > 1.0e-4 ? (r_mx - r_mn) / r_mx : 0.0;
        float tint_w = ct.a * (1.0 - smoothstep(0.15, 0.45, existing_sat));
        f0 *= mix(vec3(1.0), ct.rgb, tint_w * 0.65);
        f90 *= mix(vec3(1.0), ct.rgb, tint_w * 0.50);
    }
}
