// PT_GLINT.GLSL
//
// Glinting grains: the sun in dry sand is a count of grains that face it, not a smooth highlight.
// A pixel's footprint holds N facets; GGX's D gives the chance p that one faces the half-vector
// within the spread a facet glints over; the count k is drawn from Poisson(N p) by a hash of the
// place and the direction (not the frame's random numbers, so a glint stays where it is and
// twinkles only as the eye or the sun moves); the smooth lobe is scaled by k / (N p). That is 1 on
// average, so the sand reflects what it did, and 1 everywhere once the footprint holds many
// facets: no fade by distance. Two footprint sizes, a power of two apart, are blended as mips
// are. After Zirr and Kaplanyan, "Real-time rendering of procedural multiscale materials" (2016),
// and Deliot and Belcour, "Real-time rendering of glinty appearances using distributed binomial
// laws on anisotropic grids" (2023), whose binomial this Poisson is for a footprint's many facets.

#ifndef PT_GLINT_GLSL
#define PT_GLINT_GLSL

// Glinting facets per square metre of dry sand: about one quartz or mica face per square
// millimetre, of the 4..16 grains there
const float PT_GLINT_DENSITY = 1.0e6;
// The solid angle of half-vectors one facet glints over (sr): a grain's curvature and the
// sun's disk, about 2.6 degrees across
const float PT_GLINT_SPREAD = 2.0e-3;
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
    return float(h >> 8u) * (1.0 / 16777216.0);
}

// Whether a place with glint weight w (0..1) glints: decided per centimetre of ground, so that
// the edge of dry sand is a scatter of glinting patches, the same each frame
bool pt_glint_place(vec3 p_wu, float w)
{
    if (!(w > 0.0))
        return false;
    ivec2 c = ivec2(floor(p_wu.xy * (PT_GLINT_WU_TO_M * 100.0)));
    return pt_glint_unit(pt_glint_hash(uvec4(uvec2(c), 0x51u, 0u))) < w;
}

// k ~ Poisson(mu), drawn with the unit numbers u0 and u1
float pt_glint_poisson(float mu, float u0, float u1)
{
    if (mu > 16.0)
    {
        float z = sqrt(-2.0 * log(max(u0, 1.0e-7))) * cos(6.2831853 * u1);
        return max(mu + sqrt(mu) * z, 0.0);
    }
    float p = exp(-mu), cdf = p, k = 0.0;
    for (int i = 0; i < 40 && u0 > cdf; i++)
    {
        k += 1.0;
        p *= mu / k;
        cdf += p;
    }
    return k;
}

float pt_glint_level(float level, vec3 p_wu, vec2 slope, float d_nh)
{
    float cell_m = exp2(level);
    ivec2 c = ivec2(floor(p_wu.xy * (PT_GLINT_WU_TO_M / cell_m)));
    ivec2 d = ivec2(floor(slope * inversesqrt(PT_GLINT_SPREAD)));
    float mu = PT_GLINT_DENSITY * cell_m * cell_m * d_nh * PT_GLINT_SPREAD;
    if (mu > 1.0e4)
        return 1.0;
    if (!(mu > 1.0e-9))
        return 0.0;
    uint h = pt_glint_hash(uvec4(uvec2(c), uvec2(d) ^ (uint(int(level) + 64) << 24u)));
    uint h2 = pt_glint_hash(uvec4(h, 0x9e3779b9u, 0u, 0u));
    return pt_glint_poisson(mu, pt_glint_unit(h), pt_glint_unit(h2)) / mu;
}

// The factor on the smooth GGX lobe at place p (world units) for normal n, half-vector h, GGX alpha
// and a pixel footprint cone_wu wide, seen from v
float pt_glint_ratio(vec3 p_wu, vec3 n, vec3 v, vec3 h, float alpha, float cone_wu)
{
    float nh = dot(n, h);
    if (!(nh > 0.0) || !(h.z > 0.05))
        return 1.0;
    float a2 = alpha * alpha;
    float den = 1.0 + nh * nh * (a2 - 1.0);
    float d_nh = a2 / (3.14159265 * den * den) * nh;
    // the footprint's side on the ground, stretched where it is seen at a slant
    float side_m = cone_wu * PT_GLINT_WU_TO_M * inversesqrt(max(dot(n, v), 0.2));
    float l = log2(max(side_m, 1.0e-5));
    float l0 = floor(l);
    vec2 slope = h.xy / h.z;
    float r0 = pt_glint_level(l0, p_wu, slope, d_nh);
    float r1 = pt_glint_level(l0 + 1.0, p_wu, slope, d_nh);
    return mix(r0, r1, l - l0);
}

#endif
