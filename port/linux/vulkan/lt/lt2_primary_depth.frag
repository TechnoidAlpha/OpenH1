// LT2_PRIMARY_DEPTH.FRAG
//
// Fullscreen triangle depth-only pass for #6 Primary-Ray PT (paired with lt/e1.vert):
// converts the Euclidean ray hit distance stored in inputs.z into the window's hardware
// depth buffer (reversed depth when XGPU_VULKAN_REVERSED_DEPTH is active), masked by
// stencil bit 0 == 0 so already-rasterized first-person weapon depth is never clobbered.

#version 460
#extension GL_EXT_samplerless_texture_functions : require
#extension GL_GOOGLE_include_directive : require

#include "camera.glsl"

layout(set = 0, binding = 0, std140) uniform PrimaryUniforms
{
    vec4 camera[4];
    ivec4 corners;
    ivec4 rectangle;
    uvec4 scene_at;
    vec4 world_to_clip[4];
    vec4 prev_world_to_clip[4];
    vec4 frustum[6];
    vec4 depth_motion;
    uvec4 counts;
} primary_u;

layout(set = 0, binding = 8) uniform utexture2D in_inputs;

void main()
{
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    uvec4 words = texelFetch(in_inputs, pixel, 0);
    if ((words.y & 0x400u) == 0u)
        discard;

    vec2 low = vec2(primary_u.corners.xy);
    vec2 sz = max(vec2(primary_u.corners.zw) - low, vec2(1.0));
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / sz - 1.0;
    vec3 ray_dir = normalize(camera_ray(primary_u.camera[1].xyz, primary_u.camera[2].xyz, primary_u.camera[3].xyz, screen, 1.0));
    float hit_t = uintBitsToFloat(words.z);
    vec4 p = vec4(primary_u.camera[0].xyz + ray_dir * hit_t, 1.0);
    float w = max(dot(p, primary_u.world_to_clip[3]), 1.0e-5);
    bool rev = primary_u.depth_motion.y < 0.0;
    float z_clip = rev ? dot(p, primary_u.world_to_clip[3] - primary_u.world_to_clip[2])
                       : dot(p, primary_u.world_to_clip[2]);
    float z_ndc = clamp(z_clip / w, 0.0, 1.0);
    gl_FragDepth = clamp(primary_u.depth_motion.x + abs(primary_u.depth_motion.y) * z_ndc, 0.0, 1.0);
}
