"""GOAT Settings' dimmed rows (port/linux/game/goat_settings.inc's goat_dimmed_takes): Left, Right, A and a click
are taken with an error sound, as pre-PR af62ba7bd; RESET and PIN are not."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["steps", "presses", "others"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # Left and Right not taken (the chain's rule: FALSE, silent)
    "steps-fall-through": ('return !strcmp(name, "goat left") || !strcmp(name, "goat right") || ', "return ",
                           "steps"),
    # a click on the bar not taken
    "pick-not-taken": (' ||\n\t\t!strcmp(name, "goat pick")', "", "presses"),
    # every action taken
    "all-taken": ('return !strcmp(name, "goat left")', 'return 1 || !strcmp(name, "goat left")', "others"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_dimmed_takes")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_dimmed_takes", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_dimmed_takes", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
