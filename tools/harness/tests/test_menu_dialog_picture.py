"""A pop-up's box drawn once (port/linux/game/menu_screen.c's menu_screen_picture_hidden, docs/menu_screens.md's
<dialog>): the widget a <dialog> is made in (Quit's, the PC version's quit_screen with its alert box) draws no picture
of its own, as the dialog draws its box itself, so no larger box shows under the Quit question."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen.c"
CASES = ["dialog", "others", "closed"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # every open screen's widget hidden, a dialog or not (a settings screen's gradient lost)
    "every-screen": ("screens.open[open_index].widget == widget && screens.open[open_index].dialog_box",
                     "screens.open[open_index].widget == widget", "others"),
    # nothing hidden (master: Quit's alert box drawn under the dialog's)
    "none-hidden": ("\t\t\treturn TRUE;", "\t\t\treturn FALSE;", "dialog"),
    # the hand-written screens' state not asked
    "blocks-ignored": ("widget && screens.blocks_found && open_index", "widget && open_index", "closed"),
}


def generated(fault=None):
    code = function(read(SOURCE), "menu_screen_picture_hidden")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_dialog_picture", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_dialog_picture", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def test_drawn_without_its_picture():
    """ui_widget.c draws a hidden widget with no background picture, after a hand-written screen's own picture"""
    draw = read("source/interface/ui_widget.c")
    hook = re.search(r"if \(menu_screen_picture_hidden\(widget\)\)\s*\{(.*?)\}", draw, re.S)
    assert hook, "ui_widget.c does not ask menu_screen_picture_hidden"
    assert "pictured.background_bitmap.index = NONE;" in hook.group(1)
    assert "definition = &pictured;" in hook.group(1)
    assert draw.index("menu_screen_item_picture(widget") < hook.start()


def test_quit_is_a_dialog_in_a_pictured_widget():
    """the case is the game's: Quit's screen is a <dialog> made in quit_screen, whose definition has the alert box"""
    assert "<dialog" in read("port/assets/menus/screens/quit.xml")
    assert re.search(r'\{ "quit", "main_menu\\\\quit_select\\\\quit_screen"', read(SOURCE))
    assert re.search(r'name="main_menu/quit_select/quit_screen"[^>]*bitmap="bitmaps/alert_bkd"',
                     read("port/assets/menus/ce/main_menu.quit_select.xml"))
