// Shared by the camera, secondary hits and reconstruction guides. A model's
// mirror lookup can already have blur and a tint baked into the original cube.
#ifndef HIT_EVALS
#define HIT_EVALS (4096u * 4u + 4096u * 16u)
#endif
#ifndef EVAL_CLASS_MODEL
#define EVAL_CLASS_MODEL 2u
#endif

float pt_roughness(uint material, float roughness, bool authored)
{
    bool is_model = false;
    bool has_refl = false;
    float cube_r = 0.0;
    if (material < LT2_MATERIALS_MOST)
    {
        uint at = HIT_EVALS + material * 32u;
        if ((table.words[at + 1u] & 15u) == EVAL_CLASS_MODEL)
        {
            is_model = true;
            has_refl = max(uintBitsToFloat(table.words[at + 24u]), uintBitsToFloat(table.words[at + 25u])) > 0.0;
            uint cube = table.words[at + 8u];
            if (cube > 0u && cube < HIT_TEXTURES)
                cube_r = uintBitsToFloat(lt2_buffers[LT2_BUFFER_OWN_REFLECT + 1].words[cube]);
        }
    }
    float curated = lt2_material_value(material, LT2_MATERIAL_ROUGHNESS, -1.0);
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
    return clamp(curated >= 0.0 ? curated : roughness, 0.0, 1.0);
}

void pt_cube_tint(uint material, inout vec3 f0, inout vec3 f90)
{
    if (material < LT2_MATERIALS_MOST)
    {
        uint ev_at = HIT_EVALS + material * 32u;
        uint cube = table.words[ev_at + 8u];
        if ((table.words[ev_at + 1u] & 15u) == EVAL_CLASS_MODEL && cube > 0u && cube < HIT_TEXTURES)
        {
            vec4 ct = unpackUnorm4x8(lt2_buffers[LT2_BUFFER_OWN_REFLECT + 1].words[HIT_TEXTURES + cube]);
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
    }
}
