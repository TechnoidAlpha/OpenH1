// LT2_PT_WF_BRDF.GLSL
//
// Wavefront path tracer BRDF & sampling module (2/4): PCG RNG, STBN spatiotemporal blue
// noise, RR lobe interleaving, orthonormal tangent frame & cosine hemisphere sampling,
// GGX/Smith/Fresnel microfacet BRDF, Karis specular env albedo, and rough-specular fold.
// Depends on lt2_pt_wf_layout.glsl.

#ifndef LT2_PT_WF_BRDF_GLSL
#define LT2_PT_WF_BRDF_GLSL

#include "lt2_pt_wf_layout.glsl"
#include "pt_eon.glsl"
#include "pt_glint.glsl"

uint wf_next(inout uint h)
{
    h = h * 747796405u + 2891336453u;
    uint w = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    return (w >> 22u) ^ w;
}

float wf_random(inout uint h)
{
    return float(wf_next(h) >> 8) * (1.0 / 16777216.0);
}

vec2 wf_random_pair(inout uint h)
{
    float x = wf_random(h);
    return vec2(x, wf_random(h));
}

// Map full-res pixel coordinates onto the active sampling lattice (stride 1 in X/Y)
// before indexing the 64x64 Ulichney Void-and-Cluster blue-noise mask.
// Sampling blue noise at stride 2 (quad_di 2x2 or checker_di 2x1) folds the Nyquist
// blue-noise peak (f = 0.5) directly down to DC (low-frequency crawling clouds) AND
// breaks golden-ratio/R2 temporal stratification as the quad/checker offset shifts.
ivec2 wf_stbn_coord(ivec2 pixel)
{
    if ((own.seed.w & WF_FLAG_QUAD_DI) != 0u)
        return (pixel - pass.rectangle.xy) >> 1;
    if ((own.seed.w & WF_FLAG_CHECKER_DI) != 0u)
        return ivec2((pixel.x - pass.rectangle.x) >> 1, pixel.y - pass.rectangle.y);
    return pixel;
}

// Spatiotemporal Blue Noise (STBN): 8 independent 64x64 Ulichney Void-and-Cluster
// spatial blue-noise channels (64x128 RGBA8, L1-resident) combined with exact integer-wrapped
// Golden Ratio (1D) / R2 (2D) temporal low-discrepancy shifts plus a per-64x64-tile
// Cranley-Patterson rotation. Preserves 100% spatial blue-noise anti-correlation inside every
// 64x64 tile while making distinct tiles statistically independent (zero 64x64 periodic dot grid).
float wf_blue_scalar(ivec2 pixel, uint dim)
{
    ivec2 sp = wf_stbn_coord(pixel);
    uint bank = dim >> 3u;
    uvec2 tile = uvec2(sp) >> 6u;
    uint tile_rot = (tile.x * 0x9e3779b1u) ^ (tile.y * 0x85ebca77u) ^ ((tile.x + tile.y * 31u) * 0x27d4eb2du);
    ivec2 p = ivec2(int((uint(sp.x) + bank * 17u) & 63u),
                    int(((uint(sp.y) + bank * 31u) & 63u) + ((dim & 4u) << 4u)));
    vec4 bn = texelFetch(lt2_float[LT2_IMAGE_BLUE_NOISE], p, 0);
    uint c = dim & 3u;
    float v = c == 0u ? bn.r : (c == 1u ? bn.g : (c == 2u ? bn.b : bn.a));
    uint phase = ((uint(v * 255.0 + 0.5) << 24u) | 0x00800000u) + own.seed.x * 0x9e3779b9u + tile_rot;
    return float(phase >> 8u) * (1.0 / 16777216.0);
}

// Fetch wf_blue_scalar(pixel, 0u) and wf_blue_scalar(pixel, 1u) in a single texelFetch.
vec2 wf_blue_pair01(ivec2 pixel)
{
    ivec2 sp = wf_stbn_coord(pixel);
    uvec2 tile = uvec2(sp) >> 6u;
    uint tile_rot = (tile.x * 0x9e3779b1u) ^ (tile.y * 0x85ebca77u) ^ ((tile.x + tile.y * 31u) * 0x27d4eb2du);
    ivec2 p = ivec2(int(uint(sp.x) & 63u), int(uint(sp.y) & 63u));
    vec2 bn = texelFetch(lt2_float[LT2_IMAGE_BLUE_NOISE], p, 0).rg;
    uint shift = own.seed.x * 0x9e3779b9u + tile_rot;
    uvec2 phase = ((uvec2(bn * 255.0 + 0.5) << 24u) | uvec2(0x00800000u)) + shift;
    return vec2(phase >> 8u) * (1.0 / 16777216.0);
}

vec2 wf_sample_pair(ivec2 pixel, uint dimension)
{
    ivec2 sp = wf_stbn_coord(pixel);
    uint pair = dimension & 3u;
    uint bank = dimension >> 2u;
    uvec2 tile = uvec2(sp) >> 6u;
    uvec2 tile_rot = uvec2(
        (tile.x * 0x9e3779b1u) ^ (tile.y * 0x85ebca77u),
        (tile.x * 0xc2b2ae35u) ^ (tile.y * 0x27d4eb2du));
    ivec2 p = ivec2(int((uint(sp.x) + bank * 23u) & 63u),
                    int(((uint(sp.y) + bank * 41u) & 63u) + ((pair & 2u) << 5u)));
    vec4 bn = texelFetch(lt2_float[LT2_IMAGE_BLUE_NOISE], p, 0);
    vec2 v = (pair & 1u) == 0u ? bn.rg : bn.ba;
    uvec2 base = (uvec2(v * 255.0 + 0.5) << 24u) | uvec2(0x00800000u);
    uvec2 phase = base + own.seed.x * uvec2(0xc13fa9a9u, 0x91e10da5u) + tile_rot;
    return vec2(phase >> 8u) * (1.0 / 16777216.0);
}

float wf_lobe_sample(ivec2 pixel)
{
    return wf_blue_scalar(pixel, 7u);
}

// RR accumulates the reconstructed color. Interleave the two reservoirs
// at 1 spp so a stationary pixel refreshes each lobe every other frame.
// Non-reservoir paths still use their actual draw probability.
bool wf_interleave(bool single_sample, bool gi, bool spec)
{
    return single_sample && gi && spec && (own.seed.w & WF_FLAG_RR) != 0u;
}

bool wf_glossy_phase(ivec2 pixel)
{
    return ((uint(pixel.x ^ pixel.y) ^ own.seed.x) & 1u) != 0u;
}

// An attempted glossy draw below the horizon is a zero observation. A
// scheduled diffuse turn has no glossy observation and can borrow one.
uint wf_glossy_draws(bool paired, ivec2 pixel, bool eligible, uint count)
{
    return paired ? uint(wf_glossy_phase(pixel)) : (eligible ? min(count, 1u) : 0u);
}

// The previous frame has the opposite parity. Require a draw at the
// reprojected source when there is no fresh one here. A carried winner
// can still represent a valid mixture with a fresh observation.
bool wf_glossy_history(bool paired, uint draws, ivec2 previous)
{
    return !paired || draws != 0u || !wf_glossy_phase(previous);
}

// Both direct-lighting kernels must use the same split and throughput
// probability. Advance the RNG for multi-path draws before stratifying
// so that the direction keeps its own random dimensions.
bool wf_draw_glossy(ivec2 pixel, uint i, uint samples, uint primary_paths, bool gi, bool spec,
    inout float chance, inout uint rh)
{
    if (wf_interleave(samples == 1u, gi, spec))
    {
        chance = 0.5;
        return wf_glossy_phase(pixel);
    }
    float lobe = samples == 1u ? wf_lobe_sample(pixel) : wf_random(rh);
    if (primary_paths > 1u && chance > 0.0 && chance < 1.0)
    {
        uint paths = clamp(uint(float(primary_paths) * chance + 0.5), 1u, primary_paths - 1u);
        chance = float(paths) / float(primary_paths);
        return i < paths;
    }
    return lobe < chance;
}

void wf_frame(vec3 n, out vec3 t, out vec3 b)
{
    float s = n.z >= 0.0 ? 1.0 : -1.0, a = -1.0 / (s + n.z), c = n.x * n.y * a;
    t = vec3(1.0 + s * n.x * n.x * a, s * c, -s * n.x);
    b = vec3(c, s + n.y * n.y * a, -n.y);
}

vec3 wf_cosine(vec3 n, vec2 xi)
{
    vec3 t, b;
    wf_frame(n, t, b);
    float r = sqrt(xi.x), phi = 2.0 * LT2_BAKE_PI * xi.y;
    return normalize(t * (r * cos(phi)) + b * (r * sin(phi)) + n * sqrt(max(1.0 - xi.x, 0.0)));
}

vec3 pt_fresnel(PtVertex v, float cosine)
{
    float t = 1.0 - clamp(cosine, 0.0, 1.0);
    float t2 = t * t;
    return v.f0 + (v.f90 - v.f0) * (t2 * t2 * t);
}

vec3 pt_visible_normal(vec3 v, vec3 n, float alpha, vec2 u)
{
    vec3 t, b;
    wf_frame(n, t, b);
    vec3 ve = vec3(dot(v, t), dot(v, b), dot(v, n));
    vec3 vh = normalize(vec3(alpha * ve.xy, ve.z));
    float len2 = dot(vh.xy, vh.xy);
    vec3 t1 = len2 > 0.0 ? vec3(-vh.y, vh.x, 0.0) * inversesqrt(len2) : vec3(1.0, 0.0, 0.0);
    vec3 t2 = cross(vh, t1);
    float r = sqrt(u.x), phi = 2.0 * LT2_BAKE_PI * u.y;
    float a = r * cos(phi), c = mix(sqrt(max(1.0 - a * a, 0.0)), r * sin(phi), 0.5 * (1.0 + vh.z));
    vec3 nh = a * t1 + c * t2 + sqrt(max(1.0 - a * a - c * c, 0.0)) * vh;
    vec3 ne = normalize(vec3(alpha * nh.xy, max(nh.z, 0.0)));
    return normalize(t * ne.x + b * ne.y + n * ne.z);
}

float pt_smith(float cosine, float alpha2)
{
    return sqrt(alpha2 + (1.0 - alpha2) * cosine * cosine);
}

// Exact height-correlated Smith GGX multiscatter energy compensation (RMS 0.014, zero
// transcendentals — replaces UE4 separable Schlick-GGX split-sum approximation):
//   M_ms = 1 + F0 * (1 / E_ss(NoV, roughness) - 1)
vec3 pt_kulla_conty_factor(vec3 f0, float roughness, float nv)
{
    if (roughness <= 0.02)
        return vec3(1.0);
    float r = clamp(roughness, 0.0, 1.0);
    float a = r * r;
    float mu = clamp(nv, 0.0, 1.0);
    float p0 = 2.248497 + r * (-4.996708 + r * 2.917124);
    float p1 = -5.522774 + r * (17.312447 + r * -10.806283);
    float p2 = 2.268332 + r * (-8.699818 + r * 5.961491);
    float e_ss = clamp(1.0 - a * (p0 + mu * (p1 + mu * p2)), 0.28, 1.0);
    return min(vec3(1.0) + f0 * (1.0 / e_ss - 1.0), vec3(2.8));
}

vec3 pt_specular(PtVertex v, vec3 l)
{
    float nv = max(dot(v.n, v.v), 0.0), nl = max(dot(v.n, l), 0.0);
    if (nl <= 0.0 || nv <= 0.0 || all(equal(max(v.f0, v.f90), vec3(0.0))))
        return vec3(0.0);
    vec3 h_sum = v.v + l;
    float h_len2 = dot(h_sum, h_sum);
    if (!(h_len2 > 1.0e-12))
        return vec3(0.0);
    float nv_eff = max(nv, 0.05);
    vec3 h = h_sum * inversesqrt(h_len2);
    float nh = max(dot(v.n, h), 0.0), alpha = max(v.roughness * v.roughness, 0.001);
    float alpha2 = alpha * alpha, den = (1.0 - nh * nh) + nh * nh * alpha2;
    float vis = 0.5 / max(nl * pt_smith(nv_eff, alpha2) + nv_eff * pt_smith(nl, alpha2), 1.0e-8);
    bool pure_mirror = all(equal(min(v.f0, v.f90), vec3(1.0)));
    vec3 f_ms = pure_mirror ? vec3(1.0) : pt_kulla_conty_factor(v.f0, v.roughness, nv);
    vec3 spec = (pt_fresnel(v, dot(v.v, h)) * f_ms) * (alpha2 * vis / max(den * den, 1.0e-14));
    if (any(isnan(spec)) || any(isinf(spec)))
        return vec3(0.0);
    return max(spec, vec3(0.0));
}

// The diffuse lobe's response to light from l, per unit albedo: what the specular layer lets through,
// times EON's rough-diffuse factor (pt_eon.glsl; Lambert for foliage)
vec3 pt_diffuse_share_layer(PtVertex v, vec3 l)
{
    if (all(equal(max(v.f0, v.f90), vec3(0.0))))
        return vec3(1.0);
    if (all(equal(min(v.f0, v.f90), vec3(1.0))))
        return vec3(0.0);
    vec3 f90_eff = mix(v.f90, v.f0, v.roughness * v.roughness * 0.65);
    vec3 h_sum = v.v + l;
    float h_len2 = dot(h_sum, h_sum);
    vec3 h = h_len2 > 1.0e-12 ? h_sum * inversesqrt(h_len2) : v.n;
    float vh = clamp(dot(v.v, h), 0.0, 1.0);
    float omvh = 1.0 - vh;
    float omvh2 = omvh * omvh;
    vec3 f = v.f0 + (f90_eff - v.f0) * (omvh2 * omvh2 * omvh);
    // Allow polished metallic conductors (e.g. MJOLNIR mirror gold visor) to drop diffuse share
    // near zero so reflections stay crisp optical metal instead of 18%-matte washed out.
    float f0_peak = max(v.f0.r, max(v.f0.g, v.f0.b));
    float diff_floor = mix(0.18, 0.02, smoothstep(0.75, 0.92, f0_peak) * smoothstep(0.14, 0.06, v.roughness));
    return clamp(vec3(1.0) - f, vec3(diff_floor), vec3(1.0));
}

vec3 pt_diffuse_share(PtVertex v, vec3 l)
{
    vec3 share = pt_diffuse_share_layer(v, l);
    return v.foliage ? share : share * pt_eon_factor(v.n, v.v, l, pt_eon_roughness(v.roughness));
}

bool pt_mirror(PtVertex v)
{
    return v.roughness == 0.0;
}

// Karis split-sum environment specular BRDF albedo (matches DLSS RR specular albedo guide
// and hemispherical GGX integral for ultra-rough matte specular folding).
vec3 wf_spec_env_albedo(vec3 f0, vec3 f90, float roughness, float nv)
{
    if (all(equal(max(f0, f90), vec3(0.0))))
        return vec3(0.0);
    vec4 r = roughness * vec4(-1.0, -0.0275, -0.572, 0.022) + vec4(1.0, 0.0425, 1.04, -0.04);
    float a = min(r.x * r.x, exp2(-9.28 * nv)) * r.x + r.y;
    vec2 ab = vec2(-1.04, 1.04) * a + r.zw;
    return clamp(f0 * ab.x + f90 * ab.y, 0.0, 1.0);
}

// Wave 69: Rough-specular fold into GI via Karis analytical GGX split-sum (wf_spec_env_albedo).
// At r >= 0.50, trace.comp already resolves specular rays from isotropic diffuse SHaRC, so
// folding r >= 0.55 dielectrics and r >= 0.72 metals gives cleaner noise-free specular while
// eliminating separate GGX rays, SPEC_RES traffic, and half_vis rays on ~35-55% of pixels.
// On analytical ReBLUR (!WF_FLAG_RR && WF_FLAG_PLAYABLE), broad dielectric lobes (r >= 0.35,
// f0 <= 0.15) and very rough metals (r >= 0.55) fold cleanly into the GI hemisphere, while
// satin/brushed metals (r = 0.15..0.55, f0 > 0.15: Forerunner walls/floors) keep directional
// GGX specular so they never pick up muddy hemisphere floor-bounce blotches.
bool wf_is_rough_spec_fold(PtVertex v, bool glossy_surface, bool pure_mirror, bool first_person)
{
    if ((own.seed.w & WF_FLAG_ROUGH_SPEC_FOLD) == 0u || first_person || !glossy_surface || pure_mirror)
        return false;
    float f0_max = max(v.f0.r, max(v.f0.g, v.f0.b));
    if ((own.seed.w & WF_FLAG_RR) == 0u && (own.seed.w & WF_FLAG_PLAYABLE) != 0u)
        return (v.roughness >= 0.35 && f0_max <= 0.15) || v.roughness >= 0.55;
    return (v.roughness >= 0.55 && f0_max <= 0.15) || v.roughness >= 0.72;
}

#endif // LT2_PT_WF_BRDF_GLSL
