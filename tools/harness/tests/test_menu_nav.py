"""The keyboard's own keys on a tall screen (keys="extended"): the tab a key
chooses and the row a key moves the focus to, past headings and rows not
shown (port/linux/game/menu_nav.c)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_nav.c"
HEADER = "port/linux/game/menu_nav.h"
CASES = ["tabs", "step", "page", "group"]
FUNCTIONS = ("menu_nav_focusable", "menu_nav_tab_key", "menu_nav_first", "menu_nav_last", "menu_nav_step",
             "menu_nav_page", "menu_nav_group_first", "menu_nav_next_group", "menu_nav_group")

NEGATIVE_CONTROLS = {
    # Ctrl+Tab past the last tab not back to the first
    "tab-does-not-wrap": ((": (tab + 1) % count;", ": tab + 1;"), "tabs"),
    # Ctrl+9 the ninth tab, not the last
    "nine-not-last": (("if (digit == 9)\n\t\treturn count - 1;", "if (0)\n\t\treturn count - 1;"), "tabs"),
    # a group's first row found only from a row the focus takes
    "group-needs-focusable-start": (("if (!rows || at < 0 || at >= count)",
                                     "if (!menu_nav_focusable(rows, count, at))"), "group"),
    # the focus on a row not shown
    "step-takes-hidden": (("rows[at].kind == MENU_NAV_ROW", "rows[at].kind != MENU_NAV_HEADING"), "step"),
    # a step past the end always back to the start
    "step-wraps-off": (("return wrap ? menu_nav_first(rows, count) : from;", "return menu_nav_first(rows, count);"),
                       "step"),
    # a page past the end back to the start
    "page-wraps": (("if (next == at)\n\t\t\tbreak;", "if (next == at)\n\t\t\treturn menu_nav_first(rows, count);"),
                   "page"),
    # Shift+Tab past its own group's first row
    "group-skips-own-first": (("if (answer != from)\n\t\t\treturn answer;", "if (answer != from)\n\t\t\tanswer = from;"),
                              "group"),
}


def generated(fault=None):
    source = read(SOURCE)
    header = read(HEADER)
    code = header + "\n\n" + "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_nav", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("menu_nav", generated(fault)), case)
    assert status == CHECK_FAILED, "the code with a fault (%s) passed '%s': %s" % (control, case, output)
