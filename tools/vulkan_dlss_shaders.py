#!/usr/bin/env python3
"""Build DLSS Ray Reconstruction's composition pass for Vulkan (port/linux/vulkan/xgpu_vulkan_dlss.c).

Run with glslangValidator and spirv-val on PATH:
    python3 tools/vulkan_dlss_shaders.py
It writes port/linux/vulkan/xgpu_vulkan_dlss_shaders.inc, the SPIR-V of COMPOSE and LT_PACK below, which
xgpu_vulkan_dlss.c includes: the game needs no shader compiler. --check verifies that the checked-in file still
matches.

COMPOSE turns the shared denoiser's inputs (xgpu_vulkan_denoise.h: diffuse and specular radiance apart, the
specular's alpha its hit distance) into what Ray Reconstruction reads: one noisy colour (the radiance times its
albedo where it was demodulated, else their sum) and the hit distance alone, at the same texels as the inputs.

LT_PACK makes Ray Reconstruction's guides for the ray-traced lighting (xgpu_vulkan_lt.c, every RTX GPU: the
DLSS-RR Integration Guide, section 3.4) from the light pass's G-buffer, at the lit picture's own pixels: the world's
shaded normals with the linear roughness in w (the pre-pass's C1 guides), the depth of the camera's matrices
xgpu_vulkan_dlss.c gives (reversed, infinite far plane), the motion (pixels to where the point was the frame before:
C1's where it carries it, else the cameras'), the material pass's diffuse and specular albedo, and the reflection
rays' hit distance; the sky's (and a pixel without a material's) the guide's defaults.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import struct
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "port/linux/vulkan/xgpu_vulkan_dlss_shaders.inc"

# set 0: the inputs (texelFetch, the sampler immutable), the outputs; the push constants: the rectangle's corner
# and size, and whether the radiance is demodulated
COMPOSE = """#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform sampler2D diffuse;
layout(set = 0, binding = 1) uniform sampler2D specular;
layout(set = 0, binding = 2) uniform sampler2D diffuse_albedo;
layout(set = 0, binding = 3) uniform sampler2D specular_albedo;
layout(set = 0, binding = 4, rgba16f) uniform writeonly image2D color;
layout(set = 0, binding = 5, r32f) uniform writeonly image2D hit_distance;
layout(push_constant) uniform Compose
{
    ivec2 corner;
    ivec2 size;
    int demodulated;
} compose;

void main()
{
    ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    vec4 d, s;
    vec3 lit;

    if (any(greaterThanEqual(at, compose.size)))
        return;
    at += compose.corner;
    d = texelFetch(diffuse, at, 0);
    s = texelFetch(specular, at, 0);
    lit = d.rgb + s.rgb;
    if (compose.demodulated != 0)
        lit = d.rgb * texelFetch(diffuse_albedo, at, 0).rgb + s.rgb * texelFetch(specular_albedo, at, 0).rgb;
    imageStore(color, at, vec4(max(lit, vec3(0.0)), 1.0));
    imageStore(hit_distance, at, vec4(s.a, 0.0, 0.0, 0.0));
}
"""


# set 0: the pre-pass's inputs and guides (xgpu_spirv.h's C1), the material pass's diffuse and specular albedo and
# the reflections' guide (texelFetch, the sampler immutable); the guides Ray Reconstruction reads. The push constants:
# the pass's cameras (xgpu_stream.h's struct xgpu_world_ao_pass: position, forward, right, up; this frame's and the
# last's) and corners, and x the depth's near plane, y 1 where the reflections' guide is given
LT_PACK = """#version 450
layout(local_size_x = 8, local_size_y = 8) in;
layout(set = 0, binding = 0) uniform usampler2D inputs;
layout(set = 0, binding = 1) uniform usampler2D guides;
layout(set = 0, binding = 2) uniform sampler2D diffuse_albedo;
layout(set = 0, binding = 3) uniform sampler2D specular_albedo;
layout(set = 0, binding = 4) uniform sampler2D specular;
layout(set = 0, binding = 5, rgba16f) uniform writeonly image2D normal_roughness;
layout(set = 0, binding = 6, r32f) uniform writeonly image2D depth;
layout(set = 0, binding = 7, rg16f) uniform writeonly image2D motion;
layout(set = 0, binding = 8, rgba16f) uniform writeonly image2D diffuse_out;
layout(set = 0, binding = 9, rgba16f) uniform writeonly image2D specular_out;
layout(set = 0, binding = 10, r32f) uniform writeonly image2D hit_distance;
layout(push_constant) uniform Pack
{
    vec4 camera[4];
    vec4 previous[4];
    ivec4 corners;
    ivec4 previous_corners;
    vec4 control;
} pack;

// (xgpu.h's XGPU_WORLD_AO_INPUT_PRESENT; xgpu_spirv.h's XGPU_SPIRV_GUIDES_*)
const uint PRESENT = 0x400u;
const uint ROUGHNESS_SHIFT = 16u;
const uint ROUGHNESS_NONE = 255u;
const uint MOTION_NONE = 0u;
const uint MOTION_FLIP = 0x80008000u;
const float MOTION_RANGE = 0.25;
// (the DLSS-RR Integration Guide's section 3.4: the sky's diffuse albedo, and its hit distance, FP16's largest)
const float SKY_ALBEDO = 0.5;
const float SKY_HIT = 65504.0;

vec3 unfold(vec2 e)
{
    vec2 a = abs(e);
    float z = 1.0 - a.x - a.y;
    float t = max(-z, 0.0);
    vec2 f = e + vec2(e.x >= 0.0 ? -t : t, e.y >= 0.0 ? -t : t);
    return normalize(vec3(f, z));
}

// (lt/camera.glsl's: the cameras are the raster's, the middle ray off the view's axis by the drawn picture's offset)
vec2 off_axis(vec4 c[4])
{
    return vec2(dot(c[1].xyz, c[2].xyz) / dot(c[2].xyz, c[2].xyz), dot(c[1].xyz, c[3].xyz) / dot(c[3].xyz, c[3].xyz));
}

vec3 view_axis(vec4 c[4])
{
    vec2 off = off_axis(c);
    return c[1].xyz - c[2].xyz * off.x - c[3].xyz * off.y;
}

// where the point eye + w was in the frame before, in its pixels
vec2 was_at(vec3 w)
{
    vec3 axis = view_axis(pack.previous), pr = pack.previous[2].xyz, pu = pack.previous[3].xyz;
    vec2 size = vec2(pack.previous_corners.zw - pack.previous_corners.xy);
    vec2 was = vec2(dot(w, pr) / dot(pr, pr), dot(w, pu) / dot(pu, pu)) / max(dot(w, axis) / dot(axis, axis), 1.0e-6) -
        off_axis(pack.previous);
    return vec2(pack.previous_corners.xy) + (was + 1.0) * 0.5 * size;
}

// the drawn picture's middle the frame before less this frame's, in pixels: the jitter's change, which Ray
// Reconstruction's motion leaves out
vec2 jittered()
{
    return -off_axis(pack.previous) * 0.5 * vec2(pack.previous_corners.zw - pack.previous_corners.xy) +
        off_axis(pack.camera) * 0.5 * vec2(pack.corners.zw - pack.corners.xy);
}

void main()
{
    ivec2 at = ivec2(gl_GlobalInvocationID.xy) + pack.corners.xy;
    vec2 low, size, screen, moved;
    vec3 ray, p, n;
    vec4 diffuse, spec;
    float distance, along, roughness, hit;
    uvec4 words, guide;
    uint rough;

    if (any(greaterThanEqual(at, pack.corners.zw)))
        return;
    words = texelFetch(inputs, at, 0);
    low = vec2(pack.corners.xy);
    size = vec2(pack.corners.zw) - low;
    // (the sky, or no surface: the guide's defaults; its motion the cameras' turn alone, with the depth 0 of the
    // reversed infinite projection)
    if ((words.y & PRESENT) == 0u)
    {
        screen = (vec2(at) + 0.5 - low) * 2.0 / size - 1.0;
        ray = pack.camera[1].xyz + pack.camera[2].xyz * screen.x + pack.camera[3].xyz * screen.y;
        imageStore(normal_roughness, at, vec4(0.0));
        imageStore(depth, at, vec4(0.0));
        imageStore(motion, at, vec4(was_at(ray) - (vec2(at) + 0.5) - jittered(), 0.0, 0.0));
        imageStore(diffuse_out, at, vec4(vec3(SKY_ALBEDO), 1.0));
        imageStore(specular_out, at, vec4(0.0, 0.0, 0.0, 1.0));
        imageStore(hit_distance, at, vec4(SKY_HIT, 0.0, 0.0, 0.0));
        return;
    }
    guide = texelFetch(guides, at, 0);
    // (the shaded normal, world space; the interpolated one where it has none)
    n = unfold(unpackSnorm2x16(guide.x != 0u ? guide.x : words.x));
    rough = (guide.z >> ROUGHNESS_SHIFT) & 0xFFu;
    roughness = rough == ROUGHNESS_NONE ? 1.0 : float(rough) / 255.0;
    // (the depth of the camera's projection given with it: reversed, an infinite far plane, near / z)
    screen = (vec2(at) + 0.5 - low) * 2.0 / size - 1.0;
    ray = normalize(pack.camera[1].xyz + pack.camera[2].xyz * screen.x + pack.camera[3].xyz * screen.y);
    distance = max(uintBitsToFloat(words.z), 1.0e-3);
    p = ray * distance;
    along = dot(p, view_axis(pack.camera)) / length(view_axis(pack.camera));
    // (C1's motion: where the point is less where it was, a fraction of the window; Ray Reconstruction's: where
    // it was less where it is, in pixels)
    if (guide.w != MOTION_NONE)
        moved = -unpackSnorm2x16(guide.w ^ MOTION_FLIP) * MOTION_RANGE * size;
    else
        moved = was_at(pack.camera[0].xyz + p - pack.previous[0].xyz) - (vec2(at) + 0.5) - jittered();
    diffuse = texelFetch(diffuse_albedo, at, 0);
    spec = texelFetch(specular_albedo, at, 0);
    // (a surface the material pass did not draw (no coverage): the guide's default albedo, no specular)
    if (diffuse.a <= 0.0)
    {
        diffuse = vec4(SKY_ALBEDO);
        spec = vec4(0.0);
    }
    // (the reflection ray's hit distance, primary point to hit; FP16's largest where the reflection is the
    // environment's or there is no reflections' guide)
    hit = pack.control.y != 0.0 ? texelFetch(specular, at, 0).a : SKY_HIT;
    imageStore(normal_roughness, at, vec4(n, clamp(roughness, 0.0, 1.0)));
    imageStore(depth, at, vec4(along > 0.0 ? min(pack.control.x / along, 1.0) : 0.0, 0.0, 0.0, 0.0));
    imageStore(motion, at, vec4(moved, 0.0, 0.0));
    imageStore(diffuse_out, at, vec4(max(diffuse.rgb, vec3(0.0)), 1.0));
    imageStore(specular_out, at, vec4(max(spec.rgb, vec3(0.0)), 1.0));
    imageStore(hit_distance, at, vec4(max(hit, 0.0), 0.0, 0.0, 0.0));
}
"""


def spirv(code: str = COMPOSE, name: str = "compose") -> bytes:
    with tempfile.TemporaryDirectory() as folder:
        source = Path(folder) / f"{name}.comp"
        output = Path(folder) / f"{name}.spv"
        source.write_text(code)
        subprocess.run(["glslangValidator", "-V", "--target-env", "vulkan1.1", "-o", str(output), str(source)],
                       check=True, stdout=subprocess.DEVNULL)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.1", str(output)], check=True)
        return output.read_bytes()


def array(name: str, words: bytes) -> list:
    values = struct.unpack(f"<{len(words) // 4}I", words)
    lines = [f"static const uint32_t {name}[{len(values)}] = {{"]
    for start in range(0, len(values), 8):
        lines.append("\t" + ", ".join(f"0x{value:08x}" for value in values[start:start + 8]) + ",")
    return lines + ["};", ""]


def text() -> str:
    lines = [
        "/*",
        "XGPU_VULKAN_DLSS_SHADERS.INC",
        "",
        "Written by tools/vulkan_dlss_shaders.py: the SPIR-V of Ray Reconstruction's",
        "composition pass and the light-transport pass's guide pack (xgpu_vulkan_dlss.c).",
        "Change the GLSL there, then run it.",
        "*/",
        "",
    ]
    lines += array("dlss_compose_spirv", spirv(COMPOSE, "compose"))
    lines += array("dlss_lt_pack_spirv", spirv(LT_PACK, "lt_pack"))
    return "\n".join(lines)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--check", action="store_true", help="fail if the checked-in file differs")
    args = parser.parse_args()
    made = text()
    if args.check:
        if OUTPUT.read_text() != made:
            print(f"{OUTPUT} is not what tools/vulkan_dlss_shaders.py makes", file=sys.stderr)
            return 1
        return 0
    OUTPUT.write_text(made)
    print(f"{OUTPUT.relative_to(ROOT)} written")
    return 0


if __name__ == "__main__":
    sys.exit(main())
