"""Compile the shared material in both raster and ray sampling contexts."""

import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.mark.parametrize("stage", ["frag", "comp"])
def test_rock_surface(tmp_path, stage):
    compiler = shutil.which("glslangValidator")
    validator = shutil.which("spirv-val")
    if not compiler or not validator:
        pytest.skip("rock shader checks use glslangValidator and spirv-val")
    include = Path(__file__).with_name("rock.glsl").read_text()
    shader = tmp_path / ("test." + stage)
    output = tmp_path / "rock.spv"
    header = {
        "frag": "layout(location=0) out vec4 result;",
        "comp": "layout(local_size_x=1) in; layout(binding=0) buffer Results { vec4 result; };",
    }[stage]
    shader.write_text(
        "#version 450\n" + include + header + """
        layout(push_constant) uniform Sample { vec3 pos; float px; int profile; float ground; } s;
        void main() {
            vec3 diffuse, shaded, f0, f90;
            float roughness;
            rockSurface(s.pos, vec3(0,0,1), vec3(1,1,2), vec3(.2,.14,.09), s.px,
                        s.ground, s.profile, diffuse, shaded, roughness, f0, f90);
            result = vec4(diffuse + shaded + f0 + f90, roughness);
        }
        """
    )
    subprocess.run([compiler, "-V", "--target-env", "vulkan1.2", "-o", output, shader], check=True)
    subprocess.run([validator, "--target-env", "vulkan1.2", output], check=True)
