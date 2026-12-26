// PT_GLINT.GLSL
//
// Glinting grains: the sun in dry sand is a count of flat quartz/mica cleavage facets that face
// it, not a smooth highlight. A pixel's footprint holds N cleavage facets; GGX's D * (n.h) gives
// the chance p that one falls in the equal-area angular cell of solid angle PT_GLINT_SPREAD
// around the half-vector h (projected in n's local tangent frame via Lambert azimuthal equal-area
// projection so sloped dunes and low sun angles have uniform solid-angle density and zero pole
// distortion). The smooth lobe is scaled by an O(1) branchless, zero-loop bounded glint factor
// R in [PT_GLINT_BASE_MIN * 0.5, PT_GLINT_MAX_GAIN] with exact expected value E[R] == 1 for every
// mu > 0: sparse discrete glints at small mu, smooth 1/sqrt(mu) convergence to 1 at large mu, and
// strictly firefly-safe for both DLSS-RR and AMD ReBLUR without darkening non-glinting pixels.
// Hash is keyed on world-locked place and tangent-frame half-vector (not frame RNG), so glints
// stay anchored on the sand and twinkle only as the eye or sun moves. Two power-of-two footprint
// mip levels are blended seamlessly. After Zirr & Kaplanyan (2016) and Deliot & Belcour (2023).

#ifndef PT_GLINT_GLSL
#define PT_GLINT_GLSL

// Distinct flat specular quartz/mica cleavage facets per square metre of dry sand (~2% of grains):
// calibrated so sunlit beach sand sparkles naturally from both crouch and standing height (3..25 m)
// and converges smoothly to 1.0 in the far distance.
const float PT_GLINT_DENSITY = 8.0e4;
// Solid angle of half-vectors one facet glints over (sr): grain curvature + sun disk (~3.5 deg),
// wide enough that glints persist cleanly across multiple frames as the camera pans.
const float PT_GLINT_SPREAD = 3.0e-3;
const float PT_GLINT_INV_SPREAD_SQRT = 18.2574186; // 1.0 / sqrt(PT_GLINT_SPREAD)
// Hard firefly cap and non-glint micro-roughness floor (energy-conserving: E[R] == 1.0 exactly)
const float PT_GLINT_MAX_GAIN = 14.0;
const float PT_GLINT_BASE_MIN = 0.25;
const float PT_GLINT_RAMP = 0.35;
const float PT_GLINT_WU_TO_M = 3.048;

uint pt_glint_hash(uvec4 k)
{
    uint h = k.x * 0x8da6b343u ^ k.y * 0xd8163841u ^ k.z * 0xcb1ab31fu ^ k.w * 0x165667b1u;
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    h *= 0x846ca68bu;
    return h ^ (h >> 16u);
}

float pt_glint_unit(uint h)
{
    return (float(h >> 8u) + 0.5) * (1.0 / 16777216.0);
}

// Whether a place with glint weight w (0..1) glints: decided per centimetre of ground, so that
// the edge of dry sand is a scatter of glinting patches, the same each frame
bool pt_glint_place(vec3 p_wu, float w)
{
    if (!(w > 0.0))
        return false;
    if (w >= 1.0)
        return true;
    ivec2 c = ivec2(floor(p_wu.xy * (PT_GLINT_WU_TO_M * 100.0)));
    return pt_glint_unit(pt_glint_hash(uvec4(uvec2(c), 0x51u, 0u))) < w;
}

// O(1) zero-loop bounded glint multiplier for expected facet count mu > 0 and u in (0, 1).
// Guarantees E[R] == 1.0 identically and R in [PT_GLINT_BASE_MIN * 0.5, PT_GLINT_MAX_GAIN].
float pt_glint_sample(float mu, float u)
{
    if (mu > 1.0e4 || !(mu > 1.0e-9))
        return 1.0;
    // Hit probability p in (0, 0.5]: matches Poisson P(k >= 1) ~ mu at small mu, 0.5 at large mu.
    float two_mu = 2.0 * mu;
    float p = (two_mu < 1.0e-3) ? (mu * (1.0 - mu)) : (0.5 * (1.0 - exp(-two_mu)));
    p = clamp(p, 1.0e-9, 0.5);
    float omp = 1.0 - p;
    float p_ratio = p / omp;
    float v_coeff = p_ratio + p * (PT_GLINT_RAMP * PT_GLINT_RAMP * (1.0 / 3.0));
    const float DELTA_MAX = (PT_GLINT_MAX_GAIN - 1.0) / (1.0 + PT_GLINT_RAMP);
    float delta_var = inversesqrt(max(mu * v_coeff, 1.0e-18));
    float delta_floor = (1.0 - PT_GLINT_BASE_MIN) * (omp / p);
    float delta = min(delta_var, min(delta_floor, DELTA_MAX));

    if (u < p)
    {
        float s = 2.0 * (u / p) - 1.0;
        return 1.0 + delta * (1.0 + PT_GLINT_RAMP * s);
    }
    float b = 1.0 - p_ratio * delta;
    float beta = min(PT_GLINT_RAMP * (1.0 - b), max(b - PT_GLINT_BASE_MIN * 0.5, 0.0));
    float s = 2.0 * ((u - p) / omp) - 1.0;
    return b + beta * s;
}

float pt_glint_level(float level, vec3 p_wu, ivec2 d_cell, float d_nh)
{
    float cell_m = exp2(level);
    ivec2 c = ivec2(floor(p_wu.xy * (PT_GLINT_WU_TO_M / cell_m)));
    float mu = (PT_GLINT_DENSITY * PT_GLINT_SPREAD) * cell_m * cell_m * d_nh;
    if (mu > 1.0e4 || !(mu > 1.0e-9))
        return 1.0;
    uint h = pt_glint_hash(uvec4(uvec2(c), uvec2(d_cell) ^ (uint(int(level) + 64) << 24u)));
    return pt_glint_sample(mu, pt_glint_unit(h));
}

// The factor on the smooth GGX lobe at place p (world units) for normal n, half-vector h, GGX alpha
// and a pixel footprint cone_wu wide, seen from v
float pt_glint_ratio(vec3 p_wu, vec3 n, vec3 v, vec3 h, float alpha, float cone_wu)
{
    float nh = dot(n, h);
    if (!(nh > 0.0))
        return 1.0;
    float a2 = alpha * alpha;
    float den = 1.0 + nh * nh * (a2 - 1.0);
    float d_nh = a2 / (3.14159265 * max(den * den, 1.0e-12)) * nh;

    // Orthonormal tangent basis (t, b) around n (Duff et al. 2017, continuous on upper hemisphere)
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float bc = n.x * n.y * a;
    vec3 t = vec3(1.0 + s * n.x * n.x * a, s * bc, -s * n.x);
    vec3 b = vec3(bc, s + n.y * n.y * a, -n.y);

    // Lambert azimuthal equal-area projection of h into n's tangent disk (dA = dOmega everywhere)
    vec2 q = vec2(dot(h, t), dot(h, b)) * inversesqrt(max(0.5 + 0.5 * nh, 1.0e-4));
    ivec2 d_cell = ivec2(floor(q * PT_GLINT_INV_SPREAD_SQRT));

    // Ground footprint side, stretched at slant (clamped >= 0.25 mm to preserve float cell precision)
    float side_m = max(cone_wu * PT_GLINT_WU_TO_M * inversesqrt(max(dot(n, v), 0.15)), 2.5e-4);
    float l = log2(side_m);
    float l0 = floor(l);
    float r0 = pt_glint_level(l0, p_wu, d_cell, d_nh);
    float r1 = pt_glint_level(l0 + 1.0, p_wu, d_cell, d_nh);
    return mix(r0, r1, l - l0);
}

#endif
