"""A table's wheel="" (port/linux/game/menu_screen_tall.inc's tall_wheel_rows): the rows a desktop wheel's notches
scroll a table of scroll="pixel"'s view, each notch its wheel's rows (1 to 5; 1 when it has none), up or down."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
FUNCTIONS = ("tall_wheel_rows", "tall_wheel_scrolls", "tall_row_frame", "tall_plate_focus")
DEFINES = "#define TALL_WHEEL_MOST_ROWS 5\n\n"
CASES = ["unset", "rows", "up", "anywhere", "frames", "plate"]
RULE = "MIN(MAX(rows, 1), TALL_WHEEL_MOST_ROWS)"

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the rows not multiplied: a notch a row whatever the wheel says
    "rows-ignored": (RULE, "1", "rows"),
    # the rows not kept to 5
    "no-rows-cap": (RULE, "MAX(rows, 1)", "rows"),
    # a wheel under 1 not taken as 1
    "no-floor": (RULE, "MIN(rows, TALL_WHEEL_MOST_ROWS)", "unset"),
    # the notches' direction lost: up scrolls down
    "no-sign": ("return notches *", "return (notches < 0 ? -notches : notches) *", "up"),
    # notches rounded to whole ones (a fine wheel's half notch lost)
    "whole-notches": ("return notches *", "return (float)(long)notches *", "rows"),
    # the wheel off the rows stepping the focus, as before (P22)
    "rows-only": ("return over_rows || (wheel != NULL && !over_tabs);", "return over_rows;", "anywhere"),
    # the wheel over the tabs scrolling the rows, as preview17 had it (P39)
    "tabs-scroll": ("(wheel != NULL && !over_tabs)", "(wheel != NULL)", "anywhere"),
    # every table scrolling off its rows
    "always": ("return over_rows || (wheel != NULL && !over_tabs);", "return TRUE;", "anywhere"),
    # a table with a wheel scrolling only off its rows
    "off-only": ("return over_rows || (wheel != NULL && !over_tabs);", "return over_rows != (wheel != NULL);", "anywhere"),
    # the focus slot plated on a scrolling table, as the split had it (P22)
    "slot-plated": ("focused && !scrolls ? 1", "focused ? 1", "frames"),
    # no table plating its focus
    "focus-never": ("focused && !scrolls ? 1", "FALSE ? 1", "frames"),
    # the chosen row not marked
    "chosen-unmarked": ("marked ? 2 :", "", "frames"),
    # the engine's focus slot plated with the chosen row wheeled out of sight (P22, preview8)
    "plate-slot": ("focus_here && (!scrolls || (short)(first + slot) == chosen)", "focus_here", "plate"),
    # the slot taken as the row, the first shown not added
    "plate-no-first": ("(short)(first + slot) == chosen", "slot == chosen", "plate"),
    # a table that does not scroll plating nothing
    "plate-scroll-only": ("(!scrolls || (short)(first + slot) == chosen)", "((short)(first + slot) == chosen)",
                          "plate"),
}


def generated(fault=None):
    code = "\n\n".join(function(read(SOURCE), name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", DEFINES + code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_table_wheel", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_table_wheel", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def test_defines_match_the_source():
    source = read(SOURCE)
    for line in DEFINES.strip().splitlines():
        assert line in source, f"{line!r} is not the source's"
