"""Safe graphics recovery follows a lost display device across starts."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run  # noqa: E402

SOURCE = "port/linux/src/safe_graphics.c"
HEADER = "port/linux/src/safe_graphics.h"
CASES = ["table", "lost", "shader_driver", "state", "offer", "decide", "answer", "test_answer"]

NEGATIVE_CONTROLS = {
    "wrong-table-value": (('{ "display.max_fps", "60" }', '{ "display.max_fps", "0" }'), "table"),
    "case-sensitive-phrase": (("safe_graphics_lower((unsigned char)*at) == safe_graphics_lower((unsigned char)*match)", "(unsigned char)*at == (unsigned char)*match"), "lost"),
    "shader-driver-matches-all": (("if (safe_graphics_contains(record, safe_graphics_driver_phrases[index])) return 1;", "return 1;"), "shader_driver"),
    "apply-ordinary-crash": (("if (start->crashed && safe_graphics_device_lost(start->record))", "if (start->crashed)"), "decide"),
    "ask-while-crashed": (("plan->apply = 1; plan->state = SAFE_GRAPHICS_SESSION; plan->reason = SAFE_GRAPHICS_LOST;", "plan->apply = 1; plan->ask = 1; plan->state = SAFE_GRAPHICS_SESSION; plan->reason = SAFE_GRAPHICS_LOST;"), "decide"),
    "ignore-off": (("if (!start->offer)", "if (0)"), "decide"),
    "restore-saves": (("return answer == SAFE_GRAPHICS_KEEP;", "return answer == SAFE_GRAPHICS_RESTORE;"), "answer"),
}


def generated(fault=None):
    header = read(HEADER)
    source = read(SOURCE).replace('#include "safe_graphics.h"\n', "")
    code = header + "\n" + source
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("safe_graphics", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("safe_graphics", generated(fault)), case)
    assert status == CHECK_FAILED, "the code with a fault (%s) passed '%s': %s" % (control, case, output)
