#!/usr/bin/env python3
"""Build the SPIR-V embedded by Vulkan's menu particle galaxy.

Run with glslangValidator on PATH, or use the clone's checked compiler:
    python tools/vulkan_galaxy_shaders.py --compiler ../bin/glslang.exe

--check compares generated output without writing it.
"""

from __future__ import annotations

import argparse
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parent.parent
OUTPUT_C = ROOT / "port/linux/vulkan/xgpu_vulkan_galaxy_shaders.c"
OUTPUT_H = ROOT / "port/linux/vulkan/xgpu_vulkan_galaxy_shaders.h"

VERTEX = r'''#version 450
layout(push_constant) uniform U {
    vec4 uCam0; vec4 uCam1; vec4 uFit; vec4 uSig; vec4 uTone;
};
layout(location=0) in vec4 iA;
layout(location=1) in vec4 iB;
layout(location=0) out vec2 vQ;
layout(location=1) out vec3 vC;
void main() {
    vec2 corner = vec2(float(gl_VertexIndex & 1), float(gl_VertexIndex >> 1)) * 2.0 - 1.0;
    float c = cos(uCam1.z), s = sin(uCam1.z);
    vec2 q = vec2(c * iA.x + s * iA.y, -s * iA.x + c * iA.y);
    float si = sin(uCam1.y), ci = cos(uCam1.y);
    float Xi = q.x, Yi = -q.y * si + iA.z * ci;
    float cr = cos(uCam1.x), sr = sin(uCam1.x);
    float u = cr * Xi + sr * Yi, v = -sr * Xi + cr * Yi;
    vec2 centre = vec2(uCam0.x + u * uCam0.z, uCam0.y - v * uCam0.z * uCam0.w);
    // uCam1.w: the detail.  The mid-size particles, of 1 to 2 1x texels
    // (2.5 to 5 times the 0.4-texel floor uSig.x), are drawn this many times
    // as wide, easing back to full width over that band; each keeps its
    // light (the colour below is divided by the drawn area).  0: none.
    float sp = iA.w * uCam0.z;
    if (uCam1.w > 0.0)
        sp *= mix(uCam1.w, 1.0, smoothstep(2.5 * uSig.x, 5.0 * uSig.x, sp));
    sp = clamp(sp, uSig.x, uSig.y);
    // uTone.z, uTone.w: this pass's particles, those with sp at most uTone.z
    // (uTone.w 1: the full image) or past it (uTone.w -1: the coarse image)
    bool other = uTone.w > 0.5 ? sp > uTone.z : (uTone.w < -0.5 ? sp <= uTone.z : false);
    float trans = exp(-iB.w * (1.0 - tanh(iA.z / uFit.z)) / max(si, uSig.z));
    vec3 colour = uSig.w * iB.rgb * trans / (6.28318530718 * sp * sp);
    float extent = uFit.w * sp;
    bool outside = centre.x + extent < 0.0 || centre.x - extent > uFit.x ||
                   centre.y + extent < 0.0 || centre.y - extent > uFit.y;
    if (max(max(colour.r, colour.g), colour.b) < 1e-5 || outside || other) {
        gl_Position = vec4(2.0, 2.0, 0.0, 1.0); vQ = vec2(0.0); vC = vec3(0.0); return;
    }
    vec2 pos = centre + corner * extent;
    gl_Position = vec4(pos.x / uFit.x * 2.0 - 1.0, pos.y / uFit.y * 2.0 - 1.0, 0.0, 1.0);
    vQ = corner; vC = colour;
}
'''

FRAGMENT = r'''#version 450
layout(push_constant) uniform U {
    vec4 uCam0; vec4 uCam1; vec4 uFit; vec4 uSig; vec4 uTone;
};
layout(location=0) in vec2 vQ;
layout(location=1) in vec3 vC;
layout(location=0) out vec4 outColor;
void main() { outColor = vec4(vC * exp(-0.5 * uFit.w * uFit.w * dot(vQ, vQ)), 0.0); }
'''

RESOLVE_VERTEX = r'''#version 450
layout(location=0) out vec2 vUV;
void main() {
    vec2 p = vec2(float((gl_VertexIndex & 1) << 2) - 1.0,
                  float((gl_VertexIndex & 2) << 1) - 1.0);
    gl_Position = vec4(p, 0.0, 1.0); vUV = p * .5 + .5;
}
'''

RESOLVE_FRAGMENT = r'''#version 450
layout(set=0, binding=0) uniform sampler2D accumulation;
// the wide particles, drawn at a quarter of the size each way
layout(set=0, binding=1) uniform sampler2D coarse;
layout(push_constant) uniform U { vec4 uTone; };
layout(location=0) in vec2 vUV;
layout(location=0) out vec4 outColor;
void main() {
    vec3 c = uTone.x * (texture(accumulation, vUV).rgb + texture(coarse, vUV).rgb);
    float m = max(c.r, max(c.g, c.b));
    if (uTone.y < 1.0 && m > uTone.y) {
        float mapped = uTone.y + (1.0 - uTone.y) * (1.0 - exp(-(m - uTone.y) / (1.0 - uTone.y)));
        c *= mapped / m;
    }
    outColor = vec4(c, 1.0);
}
'''

PROGRAMS = (("particle_vertex", "vert", VERTEX), ("particle_fragment", "frag", FRAGMENT),
            ("resolve_vertex", "vert", RESOLVE_VERTEX), ("resolve_fragment", "frag", RESOLVE_FRAGMENT))


def compile_program(compiler: str, name: str, stage: str, source: str) -> list[int]:
    # Keep the compiler's transient files under the checkout.  This also
    # works for Windows sandboxes whose user TEMP is deliberately unreadable.
    with tempfile.TemporaryDirectory(dir=ROOT / "tools") as directory:
        source_path = Path(directory) / f"{name}.{stage}"
        output_path = Path(directory) / f"{name}.spv"
        source_path.write_text(source, newline="\n")
        subprocess.run([compiler, "-V", "-S", stage, "-o", str(output_path), str(source_path)], check=True,
                       stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        data = output_path.read_bytes()
    if len(data) % 4:
        raise ValueError(f"{name}: SPIR-V is not words")
    return list(struct.unpack("<%dI" % (len(data) // 4), data))


def render(words: dict[str, list[int]]) -> tuple[str, str]:
    header = '''/* Generated by tools/vulkan_galaxy_shaders.py; do not edit. */\n\n#ifndef XGPU_VULKAN_GALAXY_SHADERS_H\n#define XGPU_VULKAN_GALAXY_SHADERS_H\n\n#include <stddef.h>\n#include <stdint.h>\n\nstruct xgpu_vulkan_galaxy_module { const uint32_t *words; size_t count; };\n\nextern const struct xgpu_vulkan_galaxy_module xgpu_vulkan_galaxy_particle_vertex;\nextern const struct xgpu_vulkan_galaxy_module xgpu_vulkan_galaxy_particle_fragment;\nextern const struct xgpu_vulkan_galaxy_module xgpu_vulkan_galaxy_resolve_vertex;\nextern const struct xgpu_vulkan_galaxy_module xgpu_vulkan_galaxy_resolve_fragment;\n\n#endif\n'''
    lines = ['/* Generated by tools/vulkan_galaxy_shaders.py; do not edit. */', '', '#include "xgpu_vulkan_galaxy_shaders.h"', '']
    for name, values in words.items():
        lines.append(f"static const uint32_t {name}_words[] =")
        lines.append("{")
        for index in range(0, len(values), 8):
            lines.append("\t" + ", ".join(f"0x{word:08x}u" for word in values[index:index + 8]) + ",")
        lines.append("};")
        lines.append(f"const struct xgpu_vulkan_galaxy_module xgpu_vulkan_galaxy_{name} = {{ {name}_words, sizeof({name}_words) / sizeof({name}_words[0]) }};")
        lines.append("")
    return header, "\n".join(lines)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--compiler", default="glslangValidator")
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    compiler = shutil.which(args.compiler) or args.compiler
    words = {name: compile_program(compiler, name, stage, source) for name, stage, source in PROGRAMS}
    header, source = render(words)
    if args.check:
        if not OUTPUT_H.is_file() or not OUTPUT_C.is_file() or OUTPUT_H.read_text() != header or OUTPUT_C.read_text() != source:
            raise SystemExit("xgpu galaxy shaders are stale; run tools/vulkan_galaxy_shaders.py")
    else:
        OUTPUT_H.write_text(header, newline="\n")
        OUTPUT_C.write_text(source, newline="\n")


if __name__ == "__main__":
    main()
