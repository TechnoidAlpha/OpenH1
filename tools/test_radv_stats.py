"""Tests for tools/radv_stats.py's descriptor layout, read from a kernel's own SPIR-V
(the statistics themselves need RADV and Mesa's amdgpu drm-shim: tools/radv_stats.py)."""
from pathlib import Path
import shutil
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from tools import radv_stats  # noqa: E402
from tools import vulkan_lt_shaders as lt  # noqa: E402

KERNEL = """#version 460
#extension GL_EXT_ray_query : require
layout(local_size_x = 8) in;
layout(set = 0, binding = 0) uniform Uniforms { vec4 a; } uniforms;
layout(set = 0, binding = 1) uniform sampler2D pictures[4];
layout(set = 0, binding = 2, rgba16f) uniform image2D written;
layout(set = 0, binding = 3, std430) buffer Words { uint words[]; };
layout(set = 1, binding = 0) uniform accelerationStructureEXT scene;
layout(set = 1, binding = 1) uniform texture2D textures[];
layout(set = 1, binding = 2) uniform sampler point;
layout(set = 1, binding = 3) uniform usamplerBuffer texels;
void main()
{
    rayQueryEXT q;
    rayQueryInitializeEXT(q, scene, 0u, 0xffu, vec3(0.0), 0.0, vec3(1.0), 1.0);
    rayQueryProceedEXT(q);
    vec4 sum = uniforms.a + texture(pictures[1], vec2(0.5)) + texture(sampler2D(textures[2], point), vec2(0.5));
    imageStore(written, ivec2(0), sum + vec4(texelFetch(texels, 0)));
    words[0] = uint(sum.x);
}
"""


@pytest.mark.skipif(not shutil.which(lt.GLSLANG) and not Path(lt.GLSLANG).is_file(), reason="no glslang")
def test_layout(tmp_path):
    source = tmp_path / "kernel.comp"
    source.write_text(KERNEL)
    layout = radv_stats.layout_of(lt.spirv(source, [], validate=False))
    assert layout == [
        (0, 0, radv_stats.UNIFORM_DYNAMIC, 1),
        (0, 1, radv_stats.COMBINED, 4),
        (0, 2, radv_stats.STORAGE_IMAGE, 1),
        (0, 3, radv_stats.STORAGE, 1),
        (1, 0, radv_stats.ACCELERATION_STRUCTURE, 1),
        # (glslang sizes an unsized array indexed by constants alone: textures[2], three)
        (1, 1, radv_stats.SAMPLED_IMAGE, 3),
        (1, 2, radv_stats.SAMPLER, 1),
        (1, 3, radv_stats.UNIFORM_TEXEL, 1),
    ]


def test_statistics():
    found = radv_stats.statistics("device X\nexecutable 0 cs subgroup 32\nstat 0 VGPRs = 64\nstat 0 Spilled VGPRs = 2\n")
    assert radv_stats.pick(found, "vgprs") == 64 and radv_stats.pick(found, "Spilled VGPRs") == 2
