"""GOAT Settings' wheel over a slider (port/linux/game/goat_settings.inc's goat_engaged_kept and goat_wheel_steps):
the slider the pointer last set steps while chosen with the pointer on it, as pre-PR af62ba7bd; elsewhere it scrolls."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
FUNCTIONS = ("goat_engaged_kept", "goat_wheel_steps")
CASES = ["steps", "scrolls", "kept"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the wheel never steps (the chain's rule: it scrolls only)
    "scroll-only": ("return engaged > 0 && chosen", "return 0 && chosen", "steps"),
    # the pointer's place ignored
    "no-pointer": (" && hover == engaged - 1;", ";", "scrolls"),
    # the slider kept after the pointer left
    "kept-forever": ("engaged && hover == engaged - 1 ? engaged : 0", "engaged", "kept"),
}


def generated(fault=None):
    code = "\n\n".join(function(read(SOURCE), name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_wheel_slider", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_wheel_slider", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
