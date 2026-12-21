// PT_EON.GLSL
//
// EON, the energy-preserving Oren-Nayar diffuse BRDF (Portsmouth, Kutz and Hill, "EON: A practical
// energy-preserving rough diffuse BRDF", JCGT 2025; OpenPBR's base_diffuse_roughness), as a factor on
// Lambert: f_EON / (albedo / pi). Rough dry surfaces (sand, rock, concrete) are brighter towards the
// light behind the eye and flatter at grazing angles than Lambert draws them.
//
// The path tracer's diffuse is evaluated per unit albedo at primary hits (the denoiser demodulates
// it), so the multiple-scattering lobe, which goes as albedo squared, is evaluated at one reference
// albedo (PT_EON_RHO_MS): the factor is then a scalar, the same at every bounce. At r = 0.8 an albedo
// of 0.3..0.7 is off by at most ~6% of that lobe, which is ~1/8 of the total there.
// Sampling stays cosine-weighted: the bounces' weights carry this factor through pt_diffuse_share, so
// next-event estimation, MIS and the bounces evaluate the same BRDF against the same pdf.

#ifndef PT_EON_GLSL
#define PT_EON_GLSL

#ifndef PT_DIFFUSE_EON
#define PT_DIFFUSE_EON 1
#endif

const float PT_EON_C1 = 0.5 - 2.0 / (3.0 * 3.14159265358979);          // FON's A: 1 / (1 + C1 r)
const float PT_EON_C2 = 2.0 / 3.0 - 28.0 / (15.0 * 3.14159265358979);  // its average albedo
const float PT_EON_RHO_MS = 0.45;

// EON's diffuse roughness (about Oren-Nayar's sigma) from the surface's (GGX) roughness: smooth and
// wet surfaces stay Lambertian; dry rough ones (sand and rock at 0.8..0.95) take 0.3..0.45, where
// measured sand and soil are. At the full range (up to 1) the beach lost a quarter of its light
// towards the sun and the canyon gained a quarter away from it
float pt_eon_roughness(float roughness)
{
    return clamp((roughness - 0.5) * 2.0, 0.0, 1.0) * 0.5;
}

// FON's directional albedo, the paper's fit
float pt_eon_e_fon(float mu, float r)
{
    float m = 1.0 - mu;
    float g_over_pi = m * (0.0571085289 + m * (0.491881867 + m * (-0.332181442 + m * 0.0714429953)));
    return (1.0 + r * g_over_pi) / (1.0 + PT_EON_C1 * r);
}

// f_EON / (rho / pi) for the normal n, the direction to the eye v and to the light l. 1 (Lambert)
// at r = 0, and for light from behind the surface (transmission keeps Lambert)
float pt_eon_factor(vec3 n, vec3 v, vec3 l, float r)
{
#if PT_DIFFUSE_EON
    float mu_i = dot(n, l);
    float mu_o = dot(n, v);
    if (r <= 0.0 || mu_i <= 1.0e-4 || mu_o <= 1.0e-4)
        return 1.0;
    mu_i = min(mu_i, 1.0);
    mu_o = min(mu_o, 1.0);
    float s = dot(l, v) - mu_i * mu_o;
    float s_over_t = s > 0.0 ? s / max(mu_i, mu_o) : s;
    float a = 1.0 / (1.0 + PT_EON_C1 * r);
    float single = a * (1.0 + r * s_over_t);
    float e_avg = a * (1.0 + PT_EON_C2 * r);
    float rho_ms = PT_EON_RHO_MS * e_avg / (1.0 - PT_EON_RHO_MS * (1.0 - e_avg));
    float multi = rho_ms * max(1.0e-7, 1.0 - pt_eon_e_fon(mu_o, r)) * max(1.0e-7, 1.0 - pt_eon_e_fon(mu_i, r))
        / max(1.0e-7, 1.0 - e_avg);
    return max(single + multi, 0.0);
#else
    return 1.0;
#endif
}

#endif
