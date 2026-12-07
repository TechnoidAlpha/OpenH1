"""GOAT Settings' actions (port/linux/game/goat_settings.inc): the table's row an action is for is its place on the
table, so the row is that place from the first shown (goat.first); once the table has scrolled, A, Left, Right and a
click act on the focused row, not one above it."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["top", "scrolled", "chosen"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the place taken as the row's index (master's: a row above the focused one once scrolled)
    "place-as-index": ("return row == NONE ? chosen : (short)(first + row);", "return row == NONE ? chosen : row;",
                       "scrolled"),
    # no row given taken as the first shown, not the chosen one
    "none-as-first": ("return row == NONE ? chosen : (short)(first + row);",
                      "return row == NONE ? first : (short)(first + row);", "chosen"),
    # a row given ignored for the chosen one
    "row-ignored": ("return row == NONE ? chosen : (short)(first + row);", "return chosen;", "top"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_action_index")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_action_index", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_action_index", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
