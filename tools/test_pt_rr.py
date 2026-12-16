"""DLSS Ray Reconstruction recording and current-frame fallback without a GPU or the NVIDIA add-on."""

import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

from test_vulkan_passes import ROOT, host_platform


def test_pt_ray_reconstruction_fallback(tmp_path):
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc or not sys.platform.startswith("linux"):
        pytest.skip("needs a C compiler on Linux")
    candidates = [ROOT / f"build/{name}/third_party/vulkan-headers" for name in ("linux_x86_64", "linux_arm64")]
    headers = next((p for p in [*candidates, Path("/usr/include")] if (p / "vulkan/vulkan_core.h").exists()), None)
    if headers is None:
        pytest.skip("needs Vulkan headers (configure.py fetches them for the Linux build)")
    binary = tmp_path / "pt_rr"
    # Link only the frame recording under test. All Vulkan and NGX calls it makes are supplied by the recorder.
    subprocess.run([
        cc, "-std=gnu11", "-D_GNU_SOURCE", "-O1", "-ffunction-sections", "-fdata-sections", "-Wl,--gc-sections",
        "-Wall", "-Werror=incompatible-pointer-types", "-Wno-unused-function", f"-I{host_platform(tmp_path)}", f"-I{headers}",
        f"-I{ROOT / 'port/android/host'}", f"-I{ROOT / 'port/android/include'}", f"-I{ROOT / 'port/linux/src'}",
        str(ROOT / "port/linux/vulkan/tests/pt_rr_test.c"), "-lm", "-o", str(binary),
    ], check=True)
    subprocess.run([str(binary)], check=True)
