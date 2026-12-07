"""A control bar dragged (port/linux/game/menu_screen_tall.inc's tall_drag_along), as pre-PR's tall_slider_drag:
nothing until the pointer has moved the slop, then the value where it is along the bar, held to its ends."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
CASES = ["slop", "along", "ends"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # no slop: a click that wavers drags
    "no-slop": ("(!moved && (real)ABS(x - x0) < MENU_SLIDER_DOUBLE_SLOP)", "0", "slop"),
    # the slop kept after the drag began
    "slop-always": ("!moved && (real)ABS", "(real)ABS", "slop"),
    # not held at the ends
    "no-pin": ("PIN((long)(x - left) * 1000 / width, 0, 999)", "(long)(x - left) * 1000 / width", "ends"),
    # by the press, not the bar
    "from-press": ("(x - left)", "(x - x0)", "along"),
}


def generated(fault=None):
    code = function(read(SOURCE), "tall_drag_along")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("tall_drag_along", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("tall_drag_along", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
