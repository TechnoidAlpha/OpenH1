"""lt2, lane D: the frame's lights and the grid of the changing lights that reach each place
(port/linux/vulkan/xgpu_vulkan_lt2_lights_grid.c), without Vulkan or a GPU, and its GPU reader
(lt/lt2_lights.glsl) compiled in a kernel that calls every function.

The C core's test (port/linux/vulkan/tests/lt2_lights_test.c) checks the classification (suns, still,
changing), every light that reaches a point listed in its cell, the cap, the incremental rule, the
window's move, the bake's changes and a map's forgetting.
"""

import os
from pathlib import Path
import shutil
import subprocess

import pytest

ROOT = Path(__file__).resolve().parent.parent
VULKAN = ROOT / "port/linux/vulkan"


def test_lt2_lights_core(tmp_path):
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc:
        pytest.skip("needs a C compiler")
    binary = tmp_path / "lt2_lights"
    subprocess.run([
        cc, "-std=gnu11", "-O1", "-Wall", "-Wextra", "-Werror", f"-I{ROOT / 'port/linux/src'}", f"-I{VULKAN}",
        str(VULKAN / "tests/lt2_lights_test.c"), str(VULKAN / "xgpu_vulkan_lt2_lights_grid.c"),
        str(ROOT / "port/linux/game/lt_lights_build.c"), "-o", str(binary),
        "-lm",
    ], check=True)
    run = subprocess.run([str(binary)], capture_output=True, text=True)
    assert run.returncode == 0, run.stdout + run.stderr


KERNEL = """#version 460
#extension GL_GOOGLE_include_directive : require
#include "lt2_common.glsl"
#include "lt2_lights.glsl"

layout(local_size_x = 8, local_size_y = 8) in;

void main()
{
    ivec2 pixel;
    if (!lt2_pixel(pixel))
        return;
    vec3 p, n, shaded;
    uint owner;
    vec3 light = vec3(0.0);
    if (lt2_surface(pixel, p, n, shaded, owner))
    {
        for (int s = 0; s < lt2_sun_count(); s++)
            light += lt2_sun(s).colour.rgb * max(dot(shaded, lt2_sun_direction(s, vec2(0.25, 0.75))), 0.0);
        uvec2 r = lt2_lights_at(p);
        for (uint i = r.x; i < r.x + r.y; i++)
        {
            uint row = lt2_light_row(i);
            Lt2Light l = lt2_light_record(row);
            Lt2LightMore m = lt2_light_more(row);
            vec3 q = lt2_light_point(l, m, lt2_light_centre(l, m, lt2_first_person(owner)), p, vec2(0.5));
            light += lt2_light_unshadowed(l, m, q, p, n, shaded) + lt2_light(i).colour.rgb * 0.0;
        }
        if (lt2_still_count() > 0u)
            light += lt2_light_record(lt2_still_row(0u)).colour.rgb * 0.0;
    }
    imageStore(lt2_float_out[LT2_IMAGE_DIRECT], pixel, vec4(light, 1.0));
}
"""


def test_lt2_lights_glsl(tmp_path):
    glslang = os.environ.get("GLSLANG_VALIDATOR") or shutil.which("glslangValidator")
    if not glslang:
        pytest.skip("needs glslangValidator")
    kernel = tmp_path / "lt2_lights_check.comp"
    kernel.write_text(KERNEL)
    made = subprocess.run([glslang, "-V", "--target-env", "vulkan1.2", f"-I{VULKAN / 'lt'}", str(kernel), "-o",
                           str(tmp_path / "check.spv")], capture_output=True, text=True)
    assert made.returncode == 0, made.stdout + made.stderr
    if shutil.which("spirv-val"):
        checked = subprocess.run(["spirv-val", "--target-env", "vulkan1.2", str(tmp_path / "check.spv")],
                                 capture_output=True, text=True)
        assert checked.returncode == 0, checked.stdout + checked.stderr
