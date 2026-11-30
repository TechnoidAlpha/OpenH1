from __future__ import annotations

import importlib.util
from pathlib import Path
import re
import shutil
import subprocess
import sys

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT / "tools"))
import galaxy_particles


def test_particles_round_trip(tmp_path: Path) -> None:
    path = tmp_path / "particles.zlib"
    rows = [(0.0, -1.25, 2.5, .75, 1.0, .5, .25, .125),
            (3.0, 4.0, 5.0, 6.0, .1, .2, .3, .4)]
    galaxy_particles.write(path, rows)
    result = galaxy_particles.read(path)
    for actual, expected in zip(result, rows):
        for a, e in zip(actual, expected):
            assert abs(a - e) < .001


def test_galaxy_block_layout() -> None:
    text = (ROOT / "port/linux/src/xgpu_galaxy.h").read_text()
    assert re.search(r"sizeof\(struct xgpu_galaxy_block\) == 112", text)
    assert re.search(r"instance_data\) == 12", text)
    assert re.search(r"cam0\) == 32", text)
    assert re.search(r"tone\) == 96", text)


def test_shader_generator_check() -> None:
    compiler = shutil.which("glslangValidator")
    if compiler is None:
        import pytest
        pytest.skip("glslangValidator is not on PATH (pass --compiler to the generator)")
    subprocess.run([sys.executable, str(ROOT / "tools/vulkan_galaxy_shaders.py"),
                    "--check", "--compiler", compiler], cwd=ROOT, check=True)
