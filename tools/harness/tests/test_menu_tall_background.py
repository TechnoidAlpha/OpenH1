"""Whether the tall layout adds its own background (port/linux/game/menu_screen_tall.inc): where a screen has none
of its own, a pop-up's too, veiled in the frame's blue with the band's line as Custom Edition's."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"

CASES = ["own", "popup"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # a pop-up dimmed grey as a dialog, no veil (as before P12)
    "popup-dim": ("return background == NONE;", "return !popup && background == NONE;", "popup"),
    # the tall background over a screen's own
    "always": ("return background == NONE;", "return TRUE;", "own"),
}


def generated(control=None):
    source = read(TALL)
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", function(source, "tall_background_own") + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_tall_background", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_tall_background", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
