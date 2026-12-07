"""A slider's number as Settings shows it (port/linux/game/menu_functions.c's settings_slider_decimals): to its step's
decimals (BRIGHTNESS's 0.05: 1.00), one at least, three at most, more for a value finer than its step."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_functions.c"
CASES = ["hundredths", "tenths", "finer"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the step's decimals ignored: the value's own, trailing zeros dropped (1.0 for 1.00, the split's)
    "step-ignored": ("fabs(step * scale - floor(step * scale + 0.5)) > 1e-6 * scale ||", "", "hundredths"),
    # the value's finer decimals ignored
    "value-ignored": ("||\n\t\tfabs(value * scale - floor(value * scale + 0.5)) > 1e-6 * scale", "", "finer"),
    # no decimal at least (3 for 3.0)
    "no-least": ("int decimals = 1;\n\tdouble scale = 10.0;", "int decimals = 0;\n\tdouble scale = 1.0;",
                 "tenths"),
    # no most: a long value shown to all its digits
    "no-most": ("while (decimals < 3 &&", "while (decimals < 9 &&", "finer"),
}


def generated(fault=None):
    code = function(read(SOURCE), "settings_slider_decimals")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("settings_slider_decimals", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("settings_slider_decimals", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
