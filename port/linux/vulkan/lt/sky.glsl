// The sky map (lt/sky.frag makes it, xgpu_vulkan_lt_sky.c): the visible sky's radiance as the game draws it, in the
// pass's units (the light a white surface shows: Halo's gamma decoded, as the pass reads every picture and the sky
// tag's lights, #1559), over every direction, as an equal-area octahedral map (PBRT-v4's EqualAreaSquareToSphere:
// every texel the same solid angle, 4 pi / SKY_SIZE^2), the pyramid of its luminance (the means of 2^k x 2^k blocks),
// the alias tables that draw a texel by its luminance and the second-order spherical harmonics of its radiance. The scene's sky light: what a ray that leaves the scene
// sees (a reflection's, glass's, a bounce's) and the light the pass samples from the sky (the old light pass's sky_direct).
// The sky tag's dome and wide fills, the lightmap tool's stand-ins for it, are no light of the pass's
// (xgpu_vulkan_lt.c's lt_sky_stand_in); its narrow suns stay analytic rows (the sky draws its sun as a disk of at
// most 1, not its light).
//   sky_radiance(d)        the radiance along d, bilinear in linear light
//   sky_sample(u, pdf)     a direction drawn by the luminance: a texel by two alias tables (Walker 1977), a block
//                          of SKY_BLOCK x SKY_BLOCK texels by its mean, then a texel in it by its own; pdf its
//                          density over solid angle, sky_pdf's
//   sky_pdf(d)             that density at d: the texel's luminance over the whole map's, over 4 pi
//   sky_irradiance(n)      the light a white surface facing n shows, the whole sky unblocked: (1 / pi) times the
//                          clamped-cosine convolution of the harmonics (Ramamoorthi and Hanrahan 2001)
//   sky_mean()             the mean radiance over the sphere (the open air's e0, the fog's reference light)
// Where the sky is no light (HALO_LT_SKY_LIGHT=0, comparing; HALO_LT_KIND_OFF's dome, the workbench's terms) the
// pyramid's top and the harmonics are zeros (sky_lit false): the map is then what a ray sees alone.
// Two ages in one map (xgpu_vulkan_lt_sky.c): level 0's rgb is this frame's sky (sky_radiance); everything else (level
// 0's luminance, the pyramid, the harmonics and the alias tables) is one snapshot's, made again over the frames after
// it (lt/sky.frag's stages) and replaced whole. sky_sample, its pdf and sky_pdf read only the snapshot's, so a drawn
// direction's pdf is the density it was drawn by, whichever snapshot it is: f / pdf, with f this frame's radiance,
// stays an unbiased estimate (the snapshot only steers where samples go). Where the snapshot's luminance is 0 but
// this frame's sky is not, sky_pdf is 0 there and the balance heuristic gives that direction wholly to the cosine
// ray (sky_cosine_share 1), whose density covers every direction a surface faces: still unbiased. The harmonics
// (sky_irradiance) and the mean (sky_mean) are the snapshot's sky, a few frames behind.
#ifndef LT_SKY_GLSL
#define LT_SKY_GLSL

#define SKY_PI 3.14159265358979323846
#define SKY_SIZE 512
#define SKY_LEVELS 9
// (the harmonics' nine: row SKY_SH_ROW from x SKY_SIZE, below the pyramid's levels, which reach y SKY_SIZE / 2; the
// first's a whether the sky is a light, sky_light_on)
#define SKY_SH_ROW (SKY_SIZE - 1)
// (the alias tables' blocks: level SKY_TABLE_LEVEL's texels, SKY_BLOCK x SKY_BLOCK texels of level 0 each,
// SKY_BLOCKS x SKY_BLOCKS of them)
#define SKY_TABLE_LEVEL 4
#define SKY_BLOCK (1 << SKY_TABLE_LEVEL)
#define SKY_BLOCKS (SKY_SIZE >> SKY_TABLE_LEVEL)

float sky_luminance(vec3 c)
{
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// level k's texel t in the layout (2 SKY_SIZE x 2 SKY_SIZE): level 0 at x 0, level k (SKY_SIZE >> k a side) at
// x 2 SKY_SIZE - 2 (SKY_SIZE >> k), y 0
ivec2 sky_level_texel(int level, ivec2 t)
{
    return level == 0 ? t : t + ivec2(2 * SKY_SIZE - 2 * (SKY_SIZE >> level), 0);
}

// the alias tables' entries in the layout, below the map (lt/sky.frag's TABLE draw): level 0's texel t's at
// (t.x, SKY_SIZE + t.y), block b's at (SKY_SIZE + b.x, SKY_SIZE + b.y). An entry: x the chance its bucket keeps
// itself, y its alias (a texel's: its index in its block, row by row; a block's: its index in the map's blocks),
// z and w (a texel's) the luminance of itself and of its alias
ivec2 sky_leaf_entry(ivec2 t)
{
    return t + ivec2(0, SKY_SIZE);
}

ivec2 sky_block_entry(ivec2 b)
{
    return b + ivec2(SKY_SIZE);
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

// whether the sky is a light at all (lt/sky.frag's HIGH: the first harmonic's a), black or not: its radiance this
// frame's even where the tables' snapshot was black (sky_lit false)
bool sky_light_on()
{
    return sky_made() && texelFetch(sky_map, ivec2(SKY_SIZE, SKY_SH_ROW), 0).a > 0.0;
}

// the sky's light along d (what a bounce's or the cache's ray that leaves the scene brings): sky_radiance where the
// sky is a light, else none
vec3 sky_light(vec3 d)
{
    return sky_light_on() ? sky_radiance(d) : vec3(0.0);
}

// the density over solid angle of a direction in a texel of luminance leaf, the map's mean luminance root (the top
// level's): sky_pdf's and sky_sample's, one expression, so a drawn direction's pdf is sky_pdf's of it
float sky_texel_pdf(float leaf, float root)
{
    precise float pdf = leaf / root * (1.0 / (4.0 * SKY_PI));
    return pdf;
}

// one alias bucket of an entry (lt/sky.frag's TABLE): kept with chance e.x, else its alias; u.x rescaled to [0, 1)
// within the choice made
bool sky_alias_keeps(vec4 e, inout vec2 u)
{
    bool keep = u.x < e.x;
    u.x = keep ? u.x / e.x : (u.x - e.x) / (1.0 - e.x);
    u = min(u, vec2(0.99999994));
    return keep;
}

// a direction drawn by the luminance, in O(1): a block by the blocks' alias table, then a texel by its block's, u
// split at each choice (its bucket by the integer part of u times the buckets a side, the bucket's coin by the
// rest's x), the rest the point in the texel. Each table is the exact distribution of its weights (lt/sky.frag
// builds it), the block's mean over the map's, then the texel's over the block's mean, so the texel t is drawn with
// chance (L_4(b) / (SKY_BLOCKS^2 L_9)) (L_0(t) / (SKY_BLOCK^2 L_4(b))) = L_0(t) / (SKY_SIZE^2 L_9), L_k the
// pyramid's: over the texel's solid angle 4 pi / SKY_SIZE^2, the density L_0(t) / L_9 / 4 pi, sky_pdf's (up to the
// tables' float rounding, ~1e-4 of a bucket). Where the sky is no light, pdf 0
vec3 sky_sample(vec2 u, out float pdf)
{
    pdf = 0.0;
    if (!sky_lit())
        return vec3(0.0, 0.0, 1.0);
    float root = sky_level(SKY_LEVELS, ivec2(0));
    vec2 q = u * float(SKY_BLOCKS);
    ivec2 b = min(ivec2(q), ivec2(SKY_BLOCKS - 1));
    u = min(q - vec2(b), vec2(0.99999994));
    vec4 e = texelFetch(sky_map, sky_block_entry(b), 0);
    if (!sky_alias_keeps(e, u))
    {
        int i = int(e.y);
        b = ivec2(i % SKY_BLOCKS, i / SKY_BLOCKS);
    }
    q = u * float(SKY_BLOCK);
    ivec2 l = min(ivec2(q), ivec2(SKY_BLOCK - 1));
    u = min(q - vec2(l), vec2(0.99999994));
    ivec2 t = b * SKY_BLOCK + l;
    e = texelFetch(sky_map, sky_leaf_entry(t), 0);
    float leaf = e.z;
    if (!sky_alias_keeps(e, u))
    {
        int i = int(e.y);
        t = b * SKY_BLOCK + ivec2(i % SKY_BLOCK, i / SKY_BLOCK);
        leaf = e.w;
    }
    pdf = sky_texel_pdf(leaf, root);
    return sky_direction((vec2(t) + u) / float(SKY_SIZE));
}

// sky_sample's density at d, in 2 reads. It was the hierarchical walk's product of chances over the levels,
// prod_{k=0}^{8} L_k(t_k) / sum_{c in 2x2 children of t_{k+1}} L_k(c), t_k the level-k texel over d's level-0 texel
// t_0 = t. Each level's texel is the mean of its 2^k x 2^k block of level 0 (lt/sky.frag: levels 1 to 4 from level 0,
// 5 to 9 from level 4, each the mean of whole blocks), so the 4 children of t_{k+1} are a partition of its block into
// 4 equal blocks: their sum is 4 L_{k+1}(t_{k+1}). SKY_SIZE is a power of 2, so every texel, the edges' too, has its
// 4 children, and sky_texel clamps d to a texel of level 0. The product telescopes:
//   prod_k L_k(t_k) / (4 L_{k+1}(t_{k+1})) = L_0(t) / (4^9 L_9),   4^9 = SKY_SIZE^2 (= 2^18),
// and over the texel's solid angle (times SKY_SIZE^2 / 4 pi) the density is L_0(t) / L_9 / 4 pi. Where a level's 4
// sum to 0 the walk gave 0: then L_0(t), in it, is 0 too (luminances are not negative: sky.frag's max(colour, 0)).
// L_9 > 0 where the sky is lit. The same value up to float rounding (the stored means', ~1e-7 a level)
float sky_pdf(vec3 d)
{
    if (!sky_lit())
        return 0.0;
    return sky_texel_pdf(sky_level(0, sky_texel(d)), sky_level(SKY_LEVELS, ivec2(0)));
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
// max(n.d, 0) / pi; a ray that leaves the scene) and the sky's own sample (sky_pdf: the old light pass's sky_direct).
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
