"""A <table>'s plate and list styles in the tall layout (port/linux/game/menu_screen_tall.inc): a disabled row's
words dimmed, a row's pin mark, a list's place in the middle of the screen."""

import sys
from pathlib import Path
from xml.etree import ElementTree

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
CASES = ["dimmed", "pin-mark", "list-place"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # a dimmed color's alpha lost: a faded row drawn solid
    "alpha-lost": ("unsigned long dimmed = rgba & 0xFFUL;", "unsigned long dimmed = 0xFFUL;", "dimmed"),
    # dimmed a third of the way, not two thirds
    "dim-third": ("+ 2 * ((TALL_PLATE_SEEN", "* 2 + ((TALL_PLATE_SEEN", "dimmed"),
    # an unpinned row's hollow mark shown with the row not focused
    "hollow-unfocused": ("pin == 1 && focused ? 1 : 0", "pin == 1 ? 1 : 0", "pin-mark"),
    # a list of more rows than fit not clamped: taller than the screen
    "list-unclamped": ("listed > TALL_LIST_MOST ? TALL_LIST_MOST : listed", "listed", "list-place"),
    # a list narrower than the least
    "list-least-lost": ("columns > TALL_LIST_LEAST ? columns : TALL_LIST_LEAST", "columns", "list-place"),
    # the bar's room left out of the list's height: the list not centered with its buttons
    "bar-room-lost": ("(bar ? TALL_LIST_BAR_GAP + PROMPT_TOP + TALL_PROMPT_HEIGHT : 0)", "0", "list-place"),
}

def generated(control=None):
    source = read(TALL)
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", "\n\n".join(function(source, name) for name in
             ("tall_plate_dimmed", "tall_plate_pin_mark", "tall_list_place")) + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_table_plate", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_table_plate", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
