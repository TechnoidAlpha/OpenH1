#!/usr/bin/env python3
"""Unit test runner for the standalone deterministic CPU geometry cache
(port/linux/vulkan/rt_mesh_cache.{h,c}, Part 3 Proposal C).

Compiles rt_mesh_cache.c and port/linux/vulkan/tests/test_rt_mesh_cache.c with
-std=gnu11 -ffp-contract=off -Wall -Wextra -Werror -Wno-unused-parameter
and runs all 7 deterministic unit tests.
"""

from __future__ import annotations

import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

ROOT = Path(__file__).resolve().parents[1]


def _find_cc() -> str:
    cc = os.environ.get("CC") or shutil.which("clang") or shutil.which("cc")
    if not cc:
        raise RuntimeError("No C compiler found (need clang or cc)")
    return cc


def test_rt_mesh_cache(tmp_path: Path | None = None) -> None:
    own_tmp = None
    if tmp_path is None:
        own_tmp = tempfile.TemporaryDirectory(prefix="openh1_rt_mesh_cache_")
        work = Path(own_tmp.name)
    else:
        work = tmp_path

    try:
        cc = _find_cc()
        binary = work / "test_rt_mesh_cache"
        cmd = [
            cc,
            "-std=gnu11",
            "-O2",
            "-ffp-contract=off",
            "-Wall",
            "-Wextra",
            "-Werror",
            "-Wno-unused-parameter",
            f"-I{ROOT / 'port/linux/vulkan'}",
            str(ROOT / "port/linux/vulkan/rt_mesh_cache.c"),
            str(ROOT / "port/linux/vulkan/tests/test_rt_mesh_cache.c"),
            "-o",
            str(binary),
            "-lm",
            "-pthread",
        ]
        subprocess.run(cmd, check=True)
        cache_tmp = work / "cache_data"
        cache_tmp.mkdir(parents=True, exist_ok=True)
        res = subprocess.run([str(binary), str(cache_tmp)], capture_output=True, text=True)
        if res.returncode != 0:
            raise AssertionError(
                f"test_rt_mesh_cache failed (rc={res.returncode}):\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
            )
        assert "ALL RT_MESH_CACHE TESTS PASSED (7/7)" in res.stdout, res.stdout
    finally:
        if own_tmp is not None:
            own_tmp.cleanup()


def main() -> int:
    test_rt_mesh_cache()
    print("OK: test_rt_mesh_cache passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
