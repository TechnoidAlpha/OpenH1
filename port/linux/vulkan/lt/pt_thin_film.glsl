// PT_THIN_FILM.GLSL
//
// Zero-G-buffer material-eval thin-film iridescence (Belcour & Barla 2017 / Khronos glTF
// two-order Fourier spectral approximation, Astra 017 material upgrades).
// Applied once at material evaluation time (primary + reflection/secondary hits in
// pt_eval_pbr.glsl, MODEL raster in material_draw.frag), folding a luminance-neutral,
// energy-bounded spectral reflectance shift into (f0, f90) without expanding WF_IMG_PT_MAT.

#ifndef PT_THIN_FILM_GLSL
#define PT_THIN_FILM_GLSL

vec3 pt_thin_film_response(float opd_nm)
{
    // Rescaled to radians per micrometer so float32 stays well inside normal exponent range
    // (matches float64 Belcour-Barla reference to < 5e-6 across 150..2200 nm).
    float u = opd_nm * 0.0062831853;
    const vec4 v = vec4(4.3278e-3, 9.3046e-3, 6.6121e-3, 4.5282e-3);
    const vec4 gauss = vec4(0.8465900, 1.0002219, 1.0011225, 0.1538683);
    const vec4 freq = vec4(1.6810, 1.7953, 2.2084, 2.2399);
    vec4 h = gauss * exp(-v * (u * u)) * cos(u * freq);
    vec3 xyz = vec3(h.x + h.w, h.y, h.z);
    return vec3(
        dot(xyz, vec3( 3.2404542, -1.5371385, -0.4985314)),
        dot(xyz, vec3(-0.9692660,  1.8760108,  0.0415560)),
        dot(xyz, vec3( 0.0556434, -0.2040259,  1.0572252))
    );
}

float pt_thin_film_fresnel_s(float a, float b, float c)
{
    float r = (a - b) / max(a + b, 1.0e-5);
    float x = r * r;
    float omc = clamp(1.0 - c, 0.0, 1.0);
    float omc2 = omc * omc;
    return x + (1.0 - x) * (omc2 * omc2 * omc);
}

vec3 pt_thin_film_fresnel_v(float a, vec3 b, float c)
{
    vec3 r = (vec3(a) - b) / max(vec3(a) + b, vec3(1.0e-5));
    vec3 x = r * r;
    float omc = clamp(1.0 - c, 0.0, 1.0);
    float omc2 = omc * omc;
    return x + (vec3(1.0) - x) * (omc2 * omc2 * omc);
}

void pt_thin_film_apply(inout vec3 f0, inout vec3 f90, float mu, float d_nm, float ior, float gain)
{
    if (gain <= 0.0)
        return;
    float mu_c = clamp(mu, 0.0, 1.0);
    float sin2_t = (1.0 - mu_c * mu_c) / max(ior * ior, 1.0);
    float cos2 = sqrt(max(1.0 - sin2_t, 1.0e-6));
    float opd = 2.0 * d_nm * ior * cos2;

    vec3 sf0 = sqrt(clamp(f0, vec3(0.0), vec3(0.99)));
    vec3 base_ior = (vec3(1.0) + sf0) / max(vec3(1.0) - sf0, vec3(1.0e-3));
    float front = pt_thin_film_fresnel_s(1.0, ior, mu_c);
    vec3 back = pt_thin_film_fresnel_v(ior, base_ior, cos2);

    vec3 phase_sign = mix(vec3(1.0), vec3(-1.0), greaterThan(base_ior, vec3(ior)));
    vec3 q = sqrt(max(vec3(front) * back, vec3(0.0))) * phase_sign;
    float omf = 1.0 - front;
    vec3 coeff = back * (omf * omf) / max(vec3(1.0) - vec3(front) * back, vec3(1.0e-5)) - vec3(omf);
    vec3 delta = 2.0 * coeff * q * (pt_thin_film_response(opd) + q * pt_thin_film_response(2.0 * opd));
    float delta_luma = dot(delta, vec3(0.2126, 0.7152, 0.0722));
    vec3 change = delta - vec3(delta_luma);

    float scale = gain * smoothstep(0.06, 0.42, mu_c);
    vec3 f_new = clamp(f0 + scale * change, 0.45 * f0, 1.55 * f0 + vec3(0.016));
    vec3 g_new = f90 + (0.48 * scale) * change;
    f0 = clamp(f_new, vec3(0.0), vec3(0.95));
    f90 = clamp(g_new, vec3(0.0), vec3(0.95));
}

#endif
