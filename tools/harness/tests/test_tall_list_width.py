"""A list pop-up's width (port/linux/game/menu_screen_tall.inc's tall_list_width): the value that opened it, its
columns or its least, the widest, as pre-PR's pop-up (menu_table_popup_anchor)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
CASES = ["anchor", "least"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the anchor ignored: columns alone (the split's)
    "no-anchor": ("(short)(anchor > columns ? anchor : columns)", "columns", "anchor"),
    # the anchor alone, the columns ignored
    "no-columns": ("(short)(anchor > columns ? anchor : columns)", "anchor", "anchor"),
    # no least
    "no-least": ("width > TALL_LIST_LEAST ? width : TALL_LIST_LEAST", "width", "least"),
}


def generated(fault=None):
    code = function(read(SOURCE), "tall_list_width")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("tall_list_width", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("tall_list_width", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def test_wired():
    tall = read(SOURCE)
    assert "tall_list_width(menu_table_list_anchor, columns)" in tall
    assert tall.count("menu_table_list_anchor = tall_anchor_width(tall, target->index);") == 2
