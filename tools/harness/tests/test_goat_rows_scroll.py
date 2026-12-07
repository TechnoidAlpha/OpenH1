"""GOAT Settings' rows as a table of scroll="pixel" (port/linux/game/goat_settings.inc's goat_scroll_*, on
menu_scroll.c's model): a step stops at the ends and is always taken, the wheel scrolls the view and keeps the row
chosen, and a dimmed row takes a step's focus but not the pointer's."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
SCROLL = "port/linux/game/menu_scroll.c"
SCROLL_HEADER = "port/linux/game/menu_scroll.h"
SCROLL_FUNCTIONS = ("menu_scroll_clamp", "menu_scroll_can_take", "menu_scroll_init", "menu_scroll_most",
                    "menu_scroll_to", "menu_scroll_resize", "menu_scroll_wheel", "menu_scroll_reveal",
                    "menu_scroll_step", "menu_scroll_device")
FUNCTIONS = ("goat_scroll_takes", "goat_scroll_hover_takes", "goat_scroll_step", "goat_scroll_wheel")
CASES = ["ends", "wheel", "hover"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the step left to the engine at an end: its focus wraps
    "step-not-taken": ("menu_scroll_step(&goat_scroll, vertical, goat_scroll_takes, NULL);\n\treturn TRUE;",
                       "short was = goat_scroll.chosen;\n\tmenu_scroll_step(&goat_scroll, vertical, goat_scroll_takes, NULL);\n"
                       "\treturn goat_scroll.chosen != was;", "ends"),
    # a heading taking the focus
    "heading-takes": ("row < goat.count && !goat_row_heading(row)", "row < goat.count", "ends"),
    # the wheel moving the row chosen, as the D-pad does
    "wheel-moves-focus": ("menu_scroll_wheel(&goat_scroll, notches, 1.0f);",
                          "menu_scroll_step(&goat_scroll, (short)notches, goat_scroll_takes, NULL);", "wheel"),
    # the wheel's rows a notch not the ones the engine gives (wheel="")
    "wheel-rows": ("menu_scroll_wheel(&goat_scroll, notches, 1.0f);",
                   "menu_scroll_wheel(&goat_scroll, notches, 2.0f);", "wheel"),
    # a dimmed row taking the pointer's focus
    "hover-dimmed": ("return !listed || !goat_row_dimmed(listed);", "return TRUE;", "hover"),
}


def generated(fault=None):
    scroll = read(SCROLL_HEADER) + "\n\n" + "\n\n".join(function(read(SCROLL), name) for name in SCROLL_FUNCTIONS)
    code = "\n\n".join(function(read(SOURCE), name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("scroll.inc", scroll + "\n"), ("under_test.inc", code + "\n"))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_rows_scroll", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_rows_scroll", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
