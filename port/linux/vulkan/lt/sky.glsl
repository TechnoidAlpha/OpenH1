// The sky map (lt/sky.frag makes it, xgpu_vulkan_lt_sky.c): the visible sky as the game draws it, its radiance over
// every direction in the pass's units (Halo's gamma decoded, as the pass reads every picture), as an equal-area
// octahedral map (PBRT-v4's EqualAreaSquareToSphere: every texel the same solid angle). What a reflection's ray that
// leaves the scene sees (lt/indirect.glsl's sky_escaped). Not a light: the scene's sky light is the sky tag's sun,
// fills and dome, which the lightmap tool lit the level by.
#ifndef LT_SKY_GLSL
#define LT_SKY_GLSL

#define SKY_PI 3.14159265358979323846
#define SKY_SIZE 512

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

#ifdef SKY_MAP
// (the occlusion's set: xgpu_vulkan.h's XGPU_VULKAN_BINDING_LT_SKY; a 1x1 of zeros where there is none)
layout(set = 3, binding = 14) uniform sampler2D sky_map;

// the sky's radiance along d: the map bilinear in linear light (the upper hemisphere is the square's inner diamond,
// whole: its horizon no edge of the square)
vec3 sky_radiance(vec3 d)
{
    int size = textureSize(sky_map, 0).x;
    vec2 q = sky_square(normalize(d)) * float(size) - 0.5;
    ivec2 i = ivec2(floor(q));
    vec2 f = q - vec2(i);
    ivec2 top = ivec2(size - 1);
    vec3 a = texelFetch(sky_map, clamp(i, ivec2(0), top), 0).rgb;
    vec3 b = texelFetch(sky_map, clamp(i + ivec2(1, 0), ivec2(0), top), 0).rgb;
    vec3 c = texelFetch(sky_map, clamp(i + ivec2(0, 1), ivec2(0), top), 0).rgb;
    vec3 e = texelFetch(sky_map, clamp(i + ivec2(1, 1), ivec2(0), top), 0).rgb;
    return mix(mix(a, b, f.x), mix(c, e, f.x), f.y);
}
#endif

#endif
