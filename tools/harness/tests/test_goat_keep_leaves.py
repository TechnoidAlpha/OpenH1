"""GOAT Settings' KEEP or REVERT asked as B's SAVE leaves (port/linux/game/goat_keep_revert.inc's goat_keep_leaves),
as pre-PR af62ba7bd's: KEEP leaves Settings then; REVERT, B, an answer after the countdown's end, and KEEP asked by
APPLY stay."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_keep_revert.inc"
CASES = ["keep", "stay"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # KEEP never leaves
    "never": ("return up && leave && ", "return FALSE && ", "keep"),
    # REVERT leaves too
    "revert-leaves": (' && !strcmp(name, "goat keep")', "", "stay"),
    # APPLY's KEEP leaves
    "apply-leaves": ("up && leave && ", "up && ", "stay"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_keep_leaves")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_keep_leaves", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_keep_leaves", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
