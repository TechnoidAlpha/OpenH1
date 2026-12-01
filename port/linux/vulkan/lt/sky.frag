// The sky map (xgpu_vulkan_lt_sky.c, lt/sky.glsl): the sky the game draws (render_sky.c's model, its draws drawn again
// into a cube's six faces about the camera, side by side 3 x 2: xgpu_vulkan_stream.c's sky_capture) made into the
// map the pass reads: an equal-area octahedral map of its radiance, the pyramid of its luminance that samples it
// (hierarchical sample warping) and the second-order spherical harmonics of its radiance. Three draws, each into the
// whole of its target, each reading the one before's:
//   MAP     (the faces) -> level 0: each texel the mean of SUB x SUB directions over it of the faces' colour, decoded
//           from Halo's gamma (its framebuffer's 1 / 2.2, as the pass reads every picture: the light a white surface
//           shows, the units of the lightmap's pages and of the sky tag's lights, #1559)
//   LOW     (level 0)  -> level 0 again, and levels 1 to 4, each texel the mean of its block of level 0
//   HIGH    (LOW's)    -> LOW's again, levels 5 to SKY_LEVELS from level 4, and the harmonics from level 4
// The layout (lt/sky.glsl's): level 0 at x 0 to SKY_SIZE - 1, level k at x 2 SKY_SIZE - 2 (SKY_SIZE >> k), y 0; rgb
// the mean radiance, a its luminance; the harmonics' nine at y SKY_SH_ROW, x SKY_SIZE + i. Where the sky is no light
// (control.y 0) HIGH leaves the top level and the harmonics zeros (lt/sky.glsl's sky_lit false).
#version 460
#extension GL_GOOGLE_include_directive : require

#include "sky.glsl"

layout(set = 0, binding = 1, std140) uniform Pass
{
    // x the draw (SKY_DRAW_*), y whether the sky is a light
    ivec4 control;
    // each face's right, up and forward in the world (xgpu_vulkan_stream.c's sky_face_views)
    vec4 basis[6][3];
} pass;

layout(set = 1, binding = 0) uniform sampler2D source;

layout(location = 0) out vec4 result;

#define SKY_DRAW_MAP 0
#define SKY_DRAW_LOW 1
#define SKY_DRAW_HIGH 2
#define SKY_DRAW_COPY 3
// (the directions a map texel averages, a side)
#define SUB 3
// (the level the harmonics are summed over, and the last LOW makes)
#define SH_LEVEL 4

// the faces' colour along d, linear
vec3 face_colour(vec3 d)
{
    int face_size = textureSize(source, 0).y / 2;
    vec3 a = abs(d);
    int face = a.x >= a.y && a.x >= a.z ? (d.x >= 0.0 ? 0 : 1) : a.y >= a.z ? (d.y >= 0.0 ? 2 : 3) :
        (d.z >= 0.0 ? 4 : 5);
    vec3 r = pass.basis[face][0].xyz, u = pass.basis[face][1].xyz, f = pass.basis[face][2].xyz;
    // (the face's tangents: x right, y up; its rows from the top, as the game's screen has them)
    vec2 ndc = vec2(dot(r, d), dot(u, d)) / dot(f, d);
    ivec2 texel = clamp(ivec2(floor((vec2(ndc.x, -ndc.y) * 0.5 + 0.5) * float(face_size))), ivec2(0),
        ivec2(face_size - 1));
    vec3 colour = texelFetch(source, texel + ivec2(face % 3, face / 3) * face_size, 0).rgb;
    return pow(max(colour, vec3(0.0)), vec3(2.2));
}

// the mean of a block of level `from` (side texels of it a side), at its texel `corner`
vec4 level_mean(int from, ivec2 corner, int side)
{
    vec4 sum = vec4(0.0);
    for (int y = 0; y < side; y++)
        for (int x = 0; x < side; x++)
            sum += texelFetch(source, sky_level_texel(from, corner + ivec2(x, y)), 0);
    return sum / float(side * side);
}

// which level a texel of the layout is (-1 none) and its texel in it
int level_of(ivec2 p, out ivec2 at)
{
    at = p;
    if (p.x < SKY_SIZE)
        return 0;
    for (int level = 1; level <= SKY_LEVELS; level++)
    {
        int side = SKY_SIZE >> level, x0 = 2 * SKY_SIZE - 2 * side;
        if (p.x >= x0 && p.x < x0 + side)
        {
            at = ivec2(p.x - x0, p.y);
            return p.y < side ? level : -1;
        }
    }
    return -1;
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    int draw = pass.control.x;
    bool light = pass.control.y != 0;
    // (COPY, checking: the map as it is, HALO_LT_SKY_DUMP's)
    if (draw == SKY_DRAW_COPY)
    {
        result = texelFetch(source, p, 0);
        return;
    }
    if (draw == SKY_DRAW_MAP)
    {
        if (p.x >= SKY_SIZE)
        {
            result = vec4(0.0);
            return;
        }
        vec3 sum = vec3(0.0);
        for (int y = 0; y < SUB; y++)
            for (int x = 0; x < SUB; x++)
                sum += face_colour(sky_direction((vec2(p) + (vec2(x, y) + 0.5) / float(SUB)) / float(SKY_SIZE)));
        vec3 radiance = sum / float(SUB * SUB);
        result = vec4(radiance, sky_luminance(radiance));
        return;
    }
    // (the harmonics' row: HIGH's, from level SH_LEVEL; LOW leaves it)
    if (p.y == SKY_SH_ROW && p.x >= SKY_SIZE && p.x < SKY_SIZE + 9)
    {
        if (draw != SKY_DRAW_HIGH || !light)
        {
            result = vec4(0.0);
            return;
        }
        int index = p.x - SKY_SIZE, side = SKY_SIZE >> SH_LEVEL;
        vec3 sum = vec3(0.0);
        for (int y = 0; y < side; y++)
            for (int x = 0; x < side; x++)
            {
                vec3 d = sky_direction((vec2(x, y) + 0.5) / float(side));
                sum += texelFetch(source, sky_level_texel(SH_LEVEL, ivec2(x, y)), 0).rgb * sky_sh_basis(index, d);
            }
        // (each texel's solid angle, the map being equal-area: 4 pi over the texels)
        result = vec4(sum * (4.0 * SKY_PI / float(side * side)), 0.0);
        return;
    }
    ivec2 at;
    int level = level_of(p, at);
    if (level < 0)
    {
        result = vec4(0.0);
        return;
    }
    if (level == 0 || (draw == SKY_DRAW_HIGH && level <= SH_LEVEL))
    {
        result = texelFetch(source, p, 0);
        return;
    }
    if (draw == SKY_DRAW_LOW)
    {
        result = level <= SH_LEVEL ? level_mean(0, at << level, 1 << level) : vec4(0.0);
        return;
    }
    // (HIGH: the levels past SH_LEVEL from it; the top none where the sky is no light)
    result = level == SKY_LEVELS && !light ? vec4(0.0) :
        level_mean(SH_LEVEL, at << (level - SH_LEVEL), 1 << (level - SH_LEVEL));
}
