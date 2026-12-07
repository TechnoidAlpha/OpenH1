"""GOAT Settings opened again (port/linux/game/goat_settings.inc's goat_memory_row): the tab's row it had last, by its
model row, else its place, as pre-PR af62ba7bd's B5 (menu_nav_restore)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["found", "place", "none"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the row not looked for, its place alone
    "place-only": ("((row && rows[at].row == row) || (!row && heading && rows[at].heading == heading))", "0",
                   "found"),
    # nothing past the end: none
    "no-before": ("\treturn before;\n}", "\treturn NONE;\n}", "place"),
    # the focus given to a heading
    "heading-taken": ("if (takes(NULL, at) && ((row", "if (((row", "place"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_memory_row")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_memory_row", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_memory_row", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
