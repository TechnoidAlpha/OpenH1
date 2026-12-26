#!/usr/bin/env python3
"""Unit test runner for F8 Active Refined Meshes diagnostics
(port/linux/vulkan/rt_mesh_report.{h,c} and port/linux/src/report.c wiring,
Part 3 Proposal D).

Verifies:
1. Compiles rt_mesh_report.c + tests/test_rt_mesh_report.c with
   -std=gnu11 -ffp-contract=off -Wall -Wextra -Werror -Wno-unused-parameter
   and checks unique BLAS byte accounting, unused-tier separation, cursor-hit
   highlighting, degraded/declined visibility, sanitization, and atomic publish.
2. Extracts report_active_refined_meshes_read() from port/linux/src/report.c,
   compiles it strictly as C89 (-std=gnu89 -Wall -Wextra -Werror), links it
   with rt_mesh_report.c, and verifies the live per-PID host-publish ->
   guest-report.c read round-trip (both default XDG_CACHE_HOME path and
   HALO_RT_MESH_REPORT_PATH override).
"""

from __future__ import annotations

import os
from pathlib import Path
import re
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


def test_rt_mesh_report_unit(tmp_path: Path | None = None) -> None:
    own_tmp = None
    if tmp_path is None:
        own_tmp = tempfile.TemporaryDirectory(prefix="openh1_rt_mesh_report_")
        work = Path(own_tmp.name)
    else:
        work = tmp_path

    try:
        cc = _find_cc()
        binary = work / "test_rt_mesh_report"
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
            str(ROOT / "port/linux/vulkan/rt_mesh_report.c"),
            str(ROOT / "port/linux/vulkan/tests/test_rt_mesh_report.c"),
            "-o",
            str(binary),
            "-pthread",
        ]
        subprocess.run(cmd, check=True)
        out_dir = work / "report_out"
        out_dir.mkdir(parents=True, exist_ok=True)
        res = subprocess.run([str(binary), str(out_dir)], capture_output=True, text=True)
        if res.returncode != 0:
            raise AssertionError(
                f"test_rt_mesh_report failed (rc={res.returncode}):\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
            )
        assert "ALL RT_MESH_REPORT TESTS PASSED (2/2)" in res.stdout, res.stdout
    finally:
        if own_tmp is not None:
            own_tmp.cleanup()


def _extract_report_helper(report_c_text: str) -> str:
    m_def = re.search(r"^#define REPORT_ACTIVE_MESHES_MOST .*$", report_c_text, re.M)
    assert m_def, "REPORT_ACTIVE_MESHES_MOST not found in port/linux/src/report.c"
    start = report_c_text.index("static char *report_active_refined_meshes_read(void)")
    # Find matching closing brace at column 0
    end = report_c_text.index("\n}\n", start) + 3
    return m_def.group(0) + "\n\n" + report_c_text[start:end]


def test_report_c_roundtrip_c89(tmp_path: Path | None = None) -> None:
    own_tmp = None
    if tmp_path is None:
        own_tmp = tempfile.TemporaryDirectory(prefix="openh1_rt_mesh_report_c89_")
        work = Path(own_tmp.name)
    else:
        work = tmp_path

    try:
        cc = _find_cc()
        report_c = (ROOT / "port/linux/src/report.c").read_text(encoding="utf-8")
        assert "## Active refined meshes" in report_c, "report.c must wire ## Active refined meshes"
        helper_src = _extract_report_helper(report_c)

        guest_c = work / "guest_helper.c"
        guest_c.write_text(
            "#include <stdio.h>\n"
            "#include <stdlib.h>\n"
            "#include <string.h>\n"
            "#include <unistd.h>\n\n"
            + helper_src
            + "\nchar *test_guest_read_active_meshes(void)\n{\n"
            "    return report_active_refined_meshes_read();\n"
            "}\n",
            encoding="utf-8",
        )

        driver_c = work / "driver.c"
        driver_c.write_text(
            '#define _POSIX_C_SOURCE 200809L\n'
            '#include "rt_mesh_report.h"\n'
            '#include <stdio.h>\n'
            '#include <stdlib.h>\n'
            '#include <string.h>\n'
            'extern char *test_guest_read_active_meshes(void);\n'
            'int main(void)\n'
            '{\n'
            '    struct rt_mesh_report_entry e;\n'
            '    char *got;\n'
            '    memset(&e, 0, sizeof(e));\n'
            '    snprintf(e.model, sizeof(e.model), "vehicles/ghost/ghost");\n'
            '    snprintf(e.permutation, sizeof(e.permutation), "__base");\n'
            '    e.node = 0;\n'
            '    e.tier = RT_MESH_REPORT_TIER_NEAR;\n'
            '    snprintf(e.expected_provider, sizeof(e.expected_provider), "ghost_r7");\n'
            '    snprintf(e.actual_provider, sizeof(e.actual_provider), "ghost_r7");\n'
            '    snprintf(e.source, sizeof(e.source), "cache_disk");\n'
            '    e.revision = 7u;\n'
            '    e.input_tris = 410u;\n'
            '    e.output_tris = 11934u;\n'
            '    e.instance_count = 3u;\n'
            '    e.blas_id = 42u;\n'
            '    e.blas_bytes = 524288u;\n'
            '    snprintf(e.cache_status, sizeof(e.cache_status), "disk_hit");\n'
            '    e.cursor_hit = 1;\n'
            '    e.resident = 1;\n'
            '    rt_mesh_report_global_reset();\n'
            '    if (!rt_mesh_report_global_upsert(&e)) return 2;\n'
            '    if (!rt_mesh_report_global_publish(NULL)) return 3;\n'
            '    got = test_guest_read_active_meshes();\n'
            '    if (!got) { fprintf(stderr, "guest reader returned NULL\\n"); return 4; }\n'
            '    if (!strstr(got, "## Active refined meshes") ||\n'
            '        !strstr(got, "| [cursor] vehicles/ghost/ghost |") ||\n'
            '        !strstr(got, "524288")) {\n'
            '        fprintf(stderr, "unexpected markdown:\\n%s\\n", got);\n'
            '        free(got);\n'
            '        return 5;\n'
            '    }\n'
            '    free(got);\n'
            '    rt_mesh_report_global_reset();\n'
            '    if (test_guest_read_active_meshes() != NULL) {\n'
            '        fprintf(stderr, "stale file not removed after reset\\n");\n'
            '        return 6;\n'
            '    }\n'
            '    printf("PASS report_c_roundtrip_c89\\n");\n'
            '    return 0;\n'
            '}\n',
            encoding="utf-8",
        )

        guest_o = work / "guest_helper.o"
        host_o = work / "rt_mesh_report.o"
        driver_o = work / "driver.o"
        binary = work / "test_roundtrip"

        # Compile report.c helper strictly as gnu89 (matching game/guest C89 rules!)
        subprocess.run(
            [cc, "-std=gnu89", "-O2", "-Wall", "-Wextra", "-Werror", "-c", str(guest_c), "-o", str(guest_o)],
            check=True,
        )
        subprocess.run(
            [
                cc, "-std=gnu11", "-O2", "-ffp-contract=off", "-Wall", "-Wextra", "-Werror",
                "-Wno-unused-parameter", f"-I{ROOT / 'port/linux/vulkan'}",
                "-c", str(ROOT / "port/linux/vulkan/rt_mesh_report.c"), "-o", str(host_o),
            ],
            check=True,
        )
        subprocess.run(
            [
                cc, "-std=gnu11", "-O2", "-Wall", "-Wextra", "-Werror",
                f"-I{ROOT / 'port/linux/vulkan'}",
                "-c", str(driver_c), "-o", str(driver_o),
            ],
            check=True,
        )
        subprocess.run([cc, str(guest_o), str(host_o), str(driver_o), "-o", str(binary), "-pthread"], check=True)

        # Case 1: default XDG_CACHE_HOME per-PID path
        env1 = os.environ.copy()
        env1.pop("HALO_RT_MESH_REPORT_PATH", None)
        env1["XDG_CACHE_HOME"] = str(work / "xdg_cache")
        res1 = subprocess.run([str(binary)], env=env1, capture_output=True, text=True)
        assert res1.returncode == 0, f"XDG roundtrip failed:\n{res1.stdout}\n{res1.stderr}"
        assert "PASS report_c_roundtrip_c89" in res1.stdout

        # Case 2: explicit HALO_RT_MESH_REPORT_PATH override
        env2 = os.environ.copy()
        env2["HALO_RT_MESH_REPORT_PATH"] = str(work / "explicit_override.md")
        res2 = subprocess.run([str(binary)], env=env2, capture_output=True, text=True)
        assert res2.returncode == 0, f"override roundtrip failed:\n{res2.stdout}\n{res2.stderr}"
        assert "PASS report_c_roundtrip_c89" in res2.stdout
    finally:
        if own_tmp is not None:
            own_tmp.cleanup()


def main() -> int:
    test_rt_mesh_report_unit()
    test_report_c_roundtrip_c89()
    print("OK: test_rt_mesh_report passed")
    return 0


if __name__ == "__main__":
    sys.exit(main())
