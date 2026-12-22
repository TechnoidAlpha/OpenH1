// Motion resolve with LT2/PT prepass guides fallback (xgpu_vulkan_stream.c):
// matches tools/vulkan_post_shaders.py's MOTION_RESOLVE_SOURCE, and when opaque
// world-model replay draws were skipped in walk_replay (HALO_LT2_SKIP_MODEL_MOTION_REPLAY),
// unpacks their per-pixel motion from prepass.guides.w (material_draw_model.frag's
// motion_word) wherever prepass.depth still matches the window's final depth.
// First-person weapons and unskipped models still write objects_texture (motion.drawn)
// and take priority.
#version 460

layout(std140, set = 0, binding = 1) uniform PostUniforms
{
    vec4 metrics;
    vec4 bounds;
    vec4 hdr;
    vec4 window;
    vec4 panini;
    vec4 tangents;
    vec4 gamut;
    vec4 reproject0;
    vec4 reproject1;
    vec4 reproject2;
    vec4 reproject3;
    vec4 motion;
};

layout(set = 1, binding = 0) uniform sampler2D objects_texture;
layout(set = 1, binding = 1) uniform sampler2D depth_texture;
layout(set = 1, binding = 2) uniform usampler2D prepass_inputs;
layout(set = 1, binding = 3) uniform usampler2D prepass_guides;
layout(set = 1, binding = 4) uniform sampler2D prepass_depth;

layout(location = 0) out vec4 result;

// xgpu.h's XGPU_WORLD_AO_INPUT_LIGHTMAP (0x100) and _PRESENT (0x400),
// and xgpu_spirv.h's XGPU_SPIRV_GUIDES_MOTION_FLIP / _RANGE (lt/material_draw.frag)
const uint INPUT_LIGHTMAP = 0x100u;
const uint INPUT_PRESENT = 0x400u;
const uint GUIDES_MOTION_FLIP = 0x80008000u;
const float GUIDES_MOTION_RANGE = 0.25;

void main()
{
    // Wave 73B: bounds.y > 0.5 indicates drawn_written == 0 (no D3D8 motion objects drawn),
    // skipping textureSize + texelFetch(objects_texture) and early-exiting on cut frames
    // before touching depth_texture.
    bool no_objects = bounds.y > 0.5;
    if (no_objects && motion.w == 0.0)
    {
        result = vec4(0.0);
        return;
    }
    ivec2 texel = ivec2(gl_FragCoord.xy);
    float depth = texelFetch(depth_texture, texel, 0).r;
    float tol = max(1.5e-7, depth * 1.0e-6);
    if (!no_objects)
    {
        ivec2 obj_size = textureSize(objects_texture, 0);
        if (obj_size.x > 1 || obj_size.y > 1)
        {
            vec4 object = texelFetch(objects_texture, texel, 0);
            if (object.w > 0.5 && abs(object.z - depth) <= tol)
            {
                result = vec4(object.xy, 0.0, 1.0);
                return;
            }
        }
    }
    if (motion.w == 0.0)
    {
        result = vec4(0.0);
        return;
    }
    // Exact far-plane sky pixels always have prepass_inputs.z == 0 (no dynamic models/FP);
    // skip the 16 B/px prepass_inputs fetch and reproject directly at far-plane depth.
    // bounds.x > 0.5 indicates prepass_depth aliases depth_texture (skip duplicate fetch).
    float sky_depth = motion.z != 0.0 ? 0.0 : 1.0;
    if (depth != sky_depth)
    {
        bool depth_matches = (bounds.x > 0.5) || (abs(texelFetch(prepass_depth, texel, 0).r - depth) <= tol);
        if (depth_matches)
        {
            uvec4 inp = texelFetch(prepass_inputs, texel, 0);
            if (inp.z != 0u && inp.w != 0u)
            {
                uint word = texelFetch(prepass_guides, texel, 0).w;
                if (word != 0u)
                {
                    // guides.w packs (now - before) * vec2(0.5, -0.5) / GUIDES_MOTION_RANGE;
                    // motion_resolve outputs (before - now) * vec2(0.5, -0.5).
                    vec2 moved = -unpackSnorm2x16(word ^ GUIDES_MOTION_FLIP) * GUIDES_MOTION_RANGE;
                    result = vec4(moved, 0.0, 1.0);
                    return;
                }
                // First-person weapon pixels use FP depth range [0.9..1.0] (reversed-Z) and FP FOV:
                // never fall through to world-camera reproject0..3, which produces wild bogus MVs.
                if ((inp.w & 0xFFFFu) == 65535u)
                {
                    result = vec4(0.0, 0.0, 0.0, 1.0);
                    return;
                }
            }
        }
    }
    vec2 place = (gl_FragCoord.xy - window.xy) / window.zw;
    vec2 ndc = vec2(place.x * 2.0 - 1.0, 1.0 - place.y * 2.0) - motion.xy;
    vec4 current = vec4(ndc, motion.z != 0.0 ? 1.0 - depth : depth, 1.0);
    vec4 previous = vec4(dot(reproject0, current), dot(reproject1, current), dot(reproject2, current),
        dot(reproject3, current));
    vec2 before = previous.w > 0.0 ? previous.xy / previous.w : ndc;
    result = vec4((before - ndc) * vec2(0.5, -0.5), 0.0, 0.0);
}
