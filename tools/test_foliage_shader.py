"""Compile the same vegetation response in the lab, raster and ray paths."""

import shutil
import subprocess
from pathlib import Path

import pytest


@pytest.mark.parametrize("target", ["es300", "frag", "comp"])
def test_foliage_shader(tmp_path, target):
    compiler = shutil.which("glslangValidator")
    validator = shutil.which("spirv-val")
    if not compiler or (target != "es300" and not validator):
        pytest.skip("foliage shader checks require glslangValidator and SPIR-V Tools")
    root = Path(__file__).parent
    shared = "\n".join(
        (root / src).read_text()
        for src in (
            "rock_study/rock.glsl",
            "scenery/surface.glsl",
            "scenery/foliage.glsl",
        )
    )
    header = {
        "es300": "#version 300 es\nprecision highp float;\nprecision highp int;\n",
        "frag": "#version 450\n",
        "comp": "#version 450\n",
    }[target]
    stage = "comp" if target == "comp" else "frag"
    output = {
        "frag": "layout(location=0) out vec4 result;",
        "comp": "layout(local_size_x=1) in; layout(binding=0) buffer Results { vec4 result; };",
    }[stage]
    vary = (
        "uniform int species; uniform vec3 pos;"
        if target == "es300"
        else "layout(push_constant) uniform Params { int species; vec3 pos; };"
    )
    shader = tmp_path / f"foliage.{stage}"
    shader.write_text(
        header
        + shared
        + "\n"
        + output
        + vary
        + """
        void main() {
            SceneryFinish s=foliageSurface(species%2==0 ? SC_LEAF : SC_BARK,
                3,2,pos,vec3(0,0,1),vec3(1,1,2),vec3(.2,.14,.09),.001,pos.xy,species);
            result=vec4(s.color+s.normal+s.f0+s.f90,s.roughness+s.transmission);
        }
        """
    )
    if target == "es300":
        subprocess.run([compiler, "-l", shader], check=True)
        return
    binary = tmp_path / "foliage.spv"
    subprocess.run(
        [compiler, "-V", "--target-env", "vulkan1.2", "-o", binary, shader], check=True
    )
    subprocess.run([validator, "--target-env", "vulkan1.2", binary], check=True)
