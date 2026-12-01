// The sky map (lt/sky.frag makes it, xgpu_vulkan_lt_sky.c): the visible sky's radiance as the game draws it, in the
// pass's units (the light a white surface shows: Halo's gamma decoded, as the pass reads every picture and the sky
// tag's lights, #1559), over every direction, as an equal-area octahedral map (PBRT-v4's EqualAreaSquareToSphere:
// every texel the same solid angle, 4 pi / SKY_SIZE^2), the pyramid of its luminance (the means of 2^k x 2^k blocks)
// and the second-order spherical harmonics of its radiance. The scene's sky light: what a ray that leaves the scene
// sees (a reflection's, glass's, a bounce's) and the light the pass samples from the sky (lt/e1.frag's sky_direct).
// The sky tag's dome and wide fills, the lightmap tool's stand-ins for it, are no light of the pass's
// (xgpu_vulkan_lt.c's lt_sky_stand_in); its narrow suns stay analytic rows (the sky draws its sun as a disk of at
// most 1, not its light).
//   sky_radiance(d)        the radiance along d, bilinear in linear light
//   sky_sample(u, pdf)     a direction drawn by the luminance (hierarchical sample warping, Clarberg et al. 2005):
//                          its density over solid angle the product of the choices' chances, exact
//   sky_pdf(d)             that density at d, by the same walk
//   sky_irradiance(n)      the light a white surface facing n shows, the whole sky unblocked: (1 / pi) times the
//                          clamped-cosine convolution of the harmonics (Ramamoorthi and Hanrahan 2001)
//   sky_mean()             the mean radiance over the sphere (the open air's e0, the fog's reference light)
// Where the sky is no light (HALO_LT_SKY_LIGHT=0, comparing; HALO_LT_KIND_OFF's dome, the workbench's terms) the
// pyramid's top and the harmonics are zeros (sky_lit false): the map is then what a ray sees alone.
#ifndef LT_SKY_GLSL
#define LT_SKY_GLSL

#define SKY_PI 3.14159265358979323846
#define SKY_SIZE 512
#define SKY_LEVELS 9
// (the harmonics' nine: row SKY_SH_ROW from x SKY_SIZE, below the pyramid's levels, which reach y SKY_SIZE / 2)
#define SKY_SH_ROW (SKY_SIZE - 1)

float sky_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// level k's texel t in the layout (2 SKY_SIZE x SKY_SIZE): level 0 at x 0, level k (SKY_SIZE >> k a side) at
// x 2 SKY_SIZE - 2 (SKY_SIZE >> k), y 0
ivec2 sky_level_texel(int level, ivec2 t)
{
    return level == 0 ? t : t + ivec2(2 * SKY_SIZE - 2 * (SKY_SIZE >> level), 0);
}

// [0, 1]^2 to the unit sphere, equal-area (PBRT-v4's EqualAreaSquareToSphere)
vec3 sky_direction(vec2 p)
{
    float u = 2.0 * p.x - 1.0, v = 2.0 * p.y - 1.0, up = abs(u), vp = abs(v);
    float signed_distance = 1.0 - (up + vp), d = abs(signed_distance), r = 1.0 - d;
    float phi = (r == 0.0 ? 1.0 : (vp - up) / r + 1.0) * SKY_PI / 4.0;
    float z = signed_distance >= 0.0 ? 1.0 - r * r : -(1.0 - r * r);
    float cos_phi = u >= 0.0 ? abs(cos(phi)) : -abs(cos(phi));
    float sin_phi = v >= 0.0 ? abs(sin(phi)) : -abs(sin(phi));
    float s = r * sqrt(max(2.0 - r * r, 0.0));
    return vec3(cos_phi * s, sin_phi * s, z);
}

// the unit sphere to [0, 1]^2 (PBRT-v4's EqualAreaSphereToSquare)
vec2 sky_square(vec3 d)
{
    float x = abs(d.x), y = abs(d.y), z = abs(d.z);
    float r = sqrt(max(1.0 - z, 0.0));
    float a = max(x, y), b = min(x, y);
    b = a == 0.0 ? 0.0 : b / a;
    float phi = atan(b) * 2.0 / SKY_PI;
    if (x < y)
        phi = 1.0 - phi;
    float v = phi * r, u = r - v;
    if (d.z < 0.0)
    {
        float swap = u;
        u = 1.0 - v;
        v = 1.0 - swap;
    }
    u = d.x >= 0.0 ? u : -u;
    v = d.y >= 0.0 ? v : -v;
    return vec2(u, v) * 0.5 + 0.5;
}

ivec2 sky_texel(vec3 d)
{
    return clamp(ivec2(floor(sky_square(d) * float(SKY_SIZE))), ivec2(0), ivec2(SKY_SIZE - 1));
}

// the real spherical harmonics to l = 2, the i-th (00, 1-1, 10, 11, 2-2, 2-1, 20, 21, 22)
float sky_sh_basis(int i, vec3 d)
{
    return i == 0 ? 0.282095 : i == 1 ? 0.488603 * d.y : i == 2 ? 0.488603 * d.z : i == 3 ? 0.488603 * d.x :
        i == 4 ? 1.092548 * d.x * d.y : i == 5 ? 1.092548 * d.y * d.z : i == 6 ? 0.315392 * (3.0 * d.z * d.z - 1.0) :
        i == 7 ? 1.092548 * d.x * d.z : 0.546274 * (d.x * d.x - d.y * d.y);
}

#ifdef SKY_MAP
// (the occlusion's set: xgpu_vulkan.h's XGPU_VULKAN_BINDING_LT_SKY; a 1x1 of zeros where there is none)
layout(set = 3, binding = 14) uniform sampler2D sky_map;

// whether the map is made (not the 1x1 stand-in)
bool sky_made()
{
    return textureSize(sky_map, 0).x == 2 * SKY_SIZE;
}

// the sky's radiance along d: level 0 bilinear in linear light (the upper hemisphere is the square's inner diamond,
// whole: its horizon no edge of the square)
vec3 sky_radiance(vec3 d)
{
    if (!sky_made())
        return vec3(0.0);
    vec2 q = sky_square(normalize(d)) * float(SKY_SIZE) - 0.5;
    ivec2 i = ivec2(floor(q));
    vec2 f = q - vec2(i);
    ivec2 top = ivec2(SKY_SIZE - 1);
    vec3 a = texelFetch(sky_map, clamp(i, ivec2(0), top), 0).rgb;
    vec3 b = texelFetch(sky_map, clamp(i + ivec2(1, 0), ivec2(0), top), 0).rgb;
    vec3 c = texelFetch(sky_map, clamp(i + ivec2(0, 1), ivec2(0), top), 0).rgb;
    vec3 e = texelFetch(sky_map, clamp(i + ivec2(1, 1), ivec2(0), top), 0).rgb;
    return mix(mix(a, b, f.x), mix(c, e, f.x), f.y);
}

float sky_level(int level, ivec2 t)
{
    return texelFetch(sky_map, sky_level_texel(level, t), 0).a;
}

// whether the sky is a light (made, with light: not before a sky is drawn, nor a black one, nor where it is no light)
bool sky_lit()
{
    return sky_made() && sky_level(SKY_LEVELS, ivec2(0)) > 0.0;
}

// the sky's light along d (what a bounce's or the cache's ray that leaves the scene brings): sky_radiance where the
// sky is a light, else none
vec3 sky_light(vec3 d)
{
    return sky_lit() ? sky_radiance(d) : vec3(0.0);
}

// a direction drawn by the luminance: from the top, each level's 2 x 2 children chosen by their luminance, u reused
// (rescaled) at each choice; pdf its density over solid angle. Where the sky is no light, pdf 0
vec3 sky_sample(vec2 u, out float pdf)
{
    ivec2 t = ivec2(0);
    float chance = 1.0;
    pdf = 0.0;
    if (!sky_lit())
        return vec3(0.0, 0.0, 1.0);
    for (int level = SKY_LEVELS - 1; level >= 0; level--)
    {
        t *= 2;
        float a = sky_level(level, t), b = sky_level(level, t + ivec2(1, 0)), c = sky_level(level, t + ivec2(0, 1)),
            d = sky_level(level, t + ivec2(1, 1));
        float total = a + b + c + d;
        if (!(total > 0.0))
            return vec3(0.0, 0.0, 1.0);
        float left = (a + c) / total;
        float top, column;
        if (u.x < left)
        {
            u.x = u.x / left;
            column = a + c;
            top = a / column;
        }
        else
        {
            u.x = (u.x - left) / (1.0 - left);
            t.x += 1;
            column = b + d;
            top = b / column;
        }
        float picked;
        if (u.y < top)
        {
            u.y = u.y / top;
            picked = t.x % 2 == 0 ? a : b;
        }
        else
        {
            u.y = (u.y - top) / (1.0 - top);
            t.y += 1;
            picked = t.x % 2 == 0 ? c : d;
        }
        chance *= picked / total;
        u = min(u, vec2(0.99999994));
    }
    pdf = chance * float(SKY_SIZE * SKY_SIZE) / (4.0 * SKY_PI);
    return sky_direction((vec2(t) + u) / float(SKY_SIZE));
}

// sky_sample's density at d (the same choices' chances)
float sky_pdf(vec3 d)
{
    if (!sky_lit())
        return 0.0;
    ivec2 t = sky_texel(d);
    float chance = 1.0;
    for (int level = SKY_LEVELS - 1; level >= 0; level--)
    {
        ivec2 child = t >> level, parent = child & ~1;
        float total = sky_level(level, parent) + sky_level(level, parent + ivec2(1, 0)) +
            sky_level(level, parent + ivec2(0, 1)) + sky_level(level, parent + ivec2(1, 1));
        if (!(total > 0.0))
            return 0.0;
        chance *= sky_level(level, child) / total;
    }
    return chance * float(SKY_SIZE * SKY_SIZE) / (4.0 * SKY_PI);
}

// the light a white surface facing n shows under the whole sky unblocked: E(n) / pi from the harmonics
vec3 sky_irradiance(vec3 n)
{
    if (!sky_made())
        return vec3(0.0);
    // (the clamped cosine's bands: pi, 2 pi / 3, pi / 4)
    vec3 e = vec3(0.0);
    for (int i = 0; i < 9; i++)
    {
        float band = i == 0 ? SKY_PI : i < 4 ? 2.0 * SKY_PI / 3.0 : SKY_PI / 4.0;
        e += band * texelFetch(sky_map, ivec2(SKY_SIZE + i, SKY_SH_ROW), 0).rgb * sky_sh_basis(i, n);
    }
    // (light's own floor: the harmonics' ringing below a bright patch)
    return max(e / SKY_PI, vec3(0.0));
}

// multiple importance sampling at a pixel's surface (geometric normal n), the balance heuristic over its two
// techniques of the sky's direct light, one sample each: the bounce's cosine ray about the normal (its density
// max(n.d, 0) / pi; a ray that leaves the scene) and the sky's own sample (sky_pdf: lt/e1.frag's sky_direct).
// The cosine ray's share of the light along d; the sky sample's is the rest. The weights sum to 1 at every
// direction, so the estimate is unbiased; the balance is the variance's
float sky_cosine_share(vec3 n, vec3 d)
{
    float cosine = max(dot(n, d), 0.0) / SKY_PI, pdf = sky_pdf(d);
    return cosine > 0.0 ? cosine / (cosine + pdf) : 0.0;
}

vec3 sky_mean()
{
    return sky_made() ? texelFetch(sky_map, sky_level_texel(SKY_LEVELS, ivec2(0)), 0).rgb : vec3(0.0);
}
#endif

#endif
