"""A value's arrows and a row's mark in a tall screen's rows' band (port/linux/game/menu_screen_tall.inc's
tall_band_shown): wholly shown inside, not past an end, faded partly past, as the band's boxes are."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
CASES = ["inside", "outside", "partly"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # nothing wholly past an end dropped: a picture under the foot shows faint
    "no-outside": ("if (y1 <= low || y0 >= high)", "if (0)", "outside"),
    # no fade: a picture partly past shown whole
    "no-fade": ("1.0f - past / fade", "1.0f", "partly"),
    # the top ignored
    "no-top": ("if (low - y0 > past)", "if (0)", "partly"),
    # a picture inside faded
    "inside-faded": ("return 1.0f;", "return 0.5f;", "inside"),
}


def generated(fault=None):
    code = function(read(SOURCE), "tall_band_shown")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("tall_band_shown", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("tall_band_shown", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
