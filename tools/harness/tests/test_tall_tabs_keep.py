"""A strip of folders' tab kept in sight (port/linux/game/menu_screen_tall.inc's tall_tabs_keep), as pre-PR's: only
when the current tab or a key's focus has just changed, so the wheel can turn the strip."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
CASES = ["steady", "changed", "focus"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the current tab kept every frame (the chain's rule: the wheel undone)
    "always-shown": ("if (shown != shown_was)\n\t\treturn shown;", "return shown;", "steady"),
    # the focused tab kept every frame
    "always-focus": ("focus != focus_was && !pointer", "1", "steady"),
    # the hover kept
    "hover": (" && !pointer", "", "focus"),
    # a new current tab not kept
    "no-shown": ("if (shown != shown_was)\n\t\treturn shown;", "", "changed"),
}


def generated(fault=None):
    code = function(read(SOURCE), "tall_tabs_keep")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("tall_tabs_keep", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("tall_tabs_keep", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
