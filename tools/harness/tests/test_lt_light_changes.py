"""The light-transport pass's lights' changes and still class (port/linux/vulkan/xgpu_vulkan_lt_lights.c, #1699): the
window's lists compared by id, a light classed still demoted only when seen to change within a map, a map's first
list compared with none."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run  # noqa: E402

CASES = ["steady", "map_change", "demoted"]

CONTROLS = {
    # a map's first list compared with the last map's: its suns demoted at once (#1706's first run on b30)
    "maps-compared": (("lt_lights.fresh[window] ? 0 : lt_lights.counts[window]", "lt_lights.counts[window]"),
                      "map_change"),
    # a change never demoting
    "never-demoted": (("\t\t\t\tlt_demote(light->id);", "\t\t\t\t;"), "demoted"),
}


def generated(fault=None):
    # (the headers as text: the stream's records, the shared records' bits, the file's own header)
    decls = read("port/linux/src/xgpu_stream.h") + "\n" + read("port/linux/vulkan/lt/scene_records.glsl") + "\n"
    decls += re.sub(r'#include "xgpu_stream.h"\n', "", read("port/linux/vulkan/xgpu_vulkan_lt_lights.h"))
    code = re.sub(r'#include "(host|xgpu_stream|xgpu_vulkan_lt_lights)\.h"\n|#include "lt/scene_records.glsl"\n', "",
                  read("port/linux/vulkan/xgpu_vulkan_lt_lights.c"))
    if fault:
        code = mutated(code, *fault)
    return (("decls.inc", decls), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("lt_light_changes", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", sorted(CONTROLS))
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("lt_light_changes", generated(fault)), case)
    assert status == CHECK_FAILED, output
