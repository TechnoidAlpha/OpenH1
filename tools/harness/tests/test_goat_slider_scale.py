"""GOAT Settings' slider steps (port/linux/game/goat_settings.inc's goat_step_scale_of and goat_slider_step): ten
steps with Shift or the controller's X held, a tenth with Ctrl, stopping at the ends, as pre-PR af62ba7bd."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
READOUT = "port/linux/game/menu_readout.c"
CASES = ["scale", "steps", "ends"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the scale ignored, one step always (the chain's rule)
    "single-step": ("goat_step_scale(),\n\t\t\tslider->whole)", "MENU_READOUT_NORMAL,\n\t\t\tslider->whole)",
                    "steps"),
    # Shift and Ctrl swapped
    "keys-swapped": ("return coarse ? MENU_READOUT_COARSE : fine ? MENU_READOUT_FINE",
                     "return coarse ? MENU_READOUT_FINE : fine ? MENU_READOUT_COARSE", "scale"),
    # Ctrl ignored
    "no-fine": ("fine ? MENU_READOUT_FINE : ", "", "scale"),
}


def generated(fault=None):
    source = read(SOURCE)
    code = "\n\n".join([function(read(READOUT), "menu_readout_round"), function(read(READOUT), "menu_readout_step"),
                        function(source, "goat_step_scale_of"), function(source, "goat_slider_step")])
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_slider_scale", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_slider_scale", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
