"""A bar between a column's arrows drawn as Custom Edition's slider (port/linux/game/menu_screen_tall.inc's
tall_bar_end_radius, tall_bar_grip_left and tall_bar_grip_hollow): its fill's end square but over the last of the
way, its grip at the value inside the track, hollow under the value's words."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
FUNCTIONS = ("tall_bar_end_radius", "tall_bar_grip_left", "tall_bar_grip_hollow")
CASES = ["end-radius", "grip-left", "hollow"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the end always rounded, not only over the last of the way
    "round-always": ("!(along > TALL_BAR_ROUND_FROM)", "0", "end-radius"),
    # a line, not a smoothstep
    "linear-ease": ("radius * along * along * (3.0f - 2.0f * along)", "radius * along", "end-radius"),
    # the grip not kept inside the track
    "no-clamp": ("MIN(MAX(filled, x0 + half), x1 - half) - half", "filled - half", "grip-left"),
    # the grip about the track's start, not the value
    "at-start": ("MIN(MAX(filled, x0 + half), x1 - half) - half", "x0", "grip-left"),
    # the words' width ignored
    "half-ignored": ("left + width > middle - half && left < middle + half", "left + width > middle && left < middle",
                     "hollow"),
    # a grip touching the words counted as under them
    "inclusive": ("left + width > middle - half && left < middle + half",
                  "left + width >= middle - half && left <= middle + half", "hollow"),
}


def generated(fault=None):
    code = "\n\n".join(function(read(SOURCE), name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_bar_slider", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_bar_slider", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
