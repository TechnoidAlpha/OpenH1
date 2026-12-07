"""A list pop-up's thumb (port/linux/game/menu_screen_tall.inc's tall_list_thumb), by rows, as pre-PR's pop-up: none
while all its rows show, its height their share shown, its top by the first shown."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
CASES = ["none", "places", "least"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a thumb while all rows show
    "always": ("fit <= 0 || count <= fit", "fit <= 0", "none"),
    # the whole track tall
    "full": ("track * (real)fit / (real)count", "track", "places"),
    # its top by the first row of all, not of those that can be first
    "by-count": ("(real)(count - fit)", "(real)count", "places"),
    # no least height
    "no-least": ("MAX(TALL_THUMB_LEAST, track * (real)fit / (real)count)", "track * (real)fit / (real)count",
                 "least"),
}


def generated(fault=None):
    code = function(read(SOURCE), "tall_list_thumb")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("tall_list_thumb", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("tall_list_thumb", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def test_wired():
    tall = read(SOURCE)
    assert "tall_list_thumb(tall->view.first, tall->view.count, TALL_LIST_MOST" in function(tall, "tall_list_box_draw")
    assert "tall_list_thumb_room(tall)" in function(tall, "tall_list_outside")
