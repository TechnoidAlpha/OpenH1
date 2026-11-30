// The sky map (xgpu_vulkan_lt_sky.c, lt/sky.glsl): the sky the game draws (render_sky.c's model, its draws drawn again
// into a cube's six faces about the camera, side by side 3 x 2: xgpu_vulkan_stream.c's sky_capture) made into an
// equal-area octahedral map of its radiance: each texel the mean of SUB x SUB directions over it of the faces' colour,
// decoded from Halo's gamma (its framebuffer's 1 / 2.2, as the pass reads every picture). What a reflection's ray that
// leaves the scene sees.
#version 460
#extension GL_GOOGLE_include_directive : require

#include "sky.glsl"

layout(set = 0, binding = 1, std140) uniform Pass
{
    // each face's right, up and forward in the world (xgpu_vulkan_stream.c's sky_face_views)
    vec4 basis[6][3];
} pass;

layout(set = 1, binding = 0) uniform sampler2D faces;

layout(location = 0) out vec4 result;

// (the directions a map texel averages, a side)
#define SUB 3

// the faces' colour along d, linear
vec3 face_colour(vec3 d)
{
    int face_size = textureSize(faces, 0).y / 2;
    vec3 a = abs(d);
    int face = a.x >= a.y && a.x >= a.z ? (d.x >= 0.0 ? 0 : 1) : a.y >= a.z ? (d.y >= 0.0 ? 2 : 3) :
        (d.z >= 0.0 ? 4 : 5);
    vec3 r = pass.basis[face][0].xyz, u = pass.basis[face][1].xyz, f = pass.basis[face][2].xyz;
    // (the face's tangents: x right, y up; its rows from the top, as the game's screen has them)
    vec2 ndc = vec2(dot(r, d), dot(u, d)) / dot(f, d);
    ivec2 texel = clamp(ivec2(floor((vec2(ndc.x, -ndc.y) * 0.5 + 0.5) * float(face_size))), ivec2(0),
        ivec2(face_size - 1));
    vec3 colour = texelFetch(faces, texel + ivec2(face % 3, face / 3) * face_size, 0).rgb;
    return pow(max(colour, vec3(0.0)), vec3(2.2));
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    vec3 sum = vec3(0.0);
    for (int y = 0; y < SUB; y++)
        for (int x = 0; x < SUB; x++)
            sum += face_colour(sky_direction((vec2(p) + (vec2(x, y) + 0.5) / float(SUB)) / float(SKY_SIZE)));
    result = vec4(sum / float(SUB * SUB), 1.0);
}
