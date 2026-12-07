"""The pointer's hover sound (source/interface/ui_widget.c's ui_mouse_hover_sounds): once as it enters a widget that
takes the focus, again only after it left; none where the focus stayed, nor over a pixel-scrolling table's rows
(menu_screen_rows_sound_hover), which sound their own. A screen that takes the focus back each frame sounded at every
move."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "source/interface/ui_widget.c"
CASES = ["once", "again", "rows", "kept"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the code before the change: every move that takes the focus sounds
    "every-move": ("return took && widget != entered && !rows_own;", "return took && !rows_own;", "once"),
    # the table's rows sounded twice, by the engine too
    "rows-twice": ("return took && widget != entered && !rows_own;", "return took && widget != entered;", "rows"),
    # a widget already focused sounded
    "kept-sounds": ("return took && widget != entered && !rows_own;", "return widget != entered && !rows_own;",
                    "kept"),
}


def generated(fault=None):
    code = function(read(SOURCE), "ui_mouse_hover_sounds")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("hover_sound", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("hover_sound", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


# the hover's block uses the rule and remembers what it entered (else it sounds at every move again)
ENTERED = "\t\t\tui_mouse_hover_entered = entered;"


def test_hover_remembers_entered():
    source = read(SOURCE)
    assert "if (ui_mouse_hover_sounds(ui_mouse_take_focus(target->widget)" in source, "the hover does not use the rule"
    assert ENTERED in source, "the hover does not remember the widget it entered"


def test_negative_control_hover_forgets():
    faulty = read(SOURCE).replace(ENTERED, "")
    assert faulty != read(SOURCE), "the line moved: the control no longer removes it"
    assert ENTERED not in faulty, "the hover forgetting what it entered passed: the test cannot see it"
