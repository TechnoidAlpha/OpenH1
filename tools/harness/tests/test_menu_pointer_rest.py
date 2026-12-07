"""A read of the pointer that gives no focus on a screen with a table of scroll="pixel" (menu_screen.c's
menu_pointer_rests, as the pre-split GOAT Settings had it): a screen come on top takes no row until the pointer moved 4
units from where it was then (B4), and while the keys moved the focus last a move under 4 units from where the pointer
rested is its jitter (BN01); ui_widget.c drops such a move's hover."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

SCREEN = "port/linux/game/menu_screen.c"
WIDGET = "source/interface/ui_widget.c"
CASES = ["came-on-top", "keys-last"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # no B4: the click that opened a screen a hover on it
    "no-b4": ("if (scrolling && !rest->moved_since_top)", "if (0)", "came-on-top"),
    # a new screen's place taken from this read, not the last: a click's own move kept
    "top-from-now": ("rest->top_x = rest->known ? rest->x : x;", "rest->top_x = x;", "came-on-top"),
    # no BN01: the resting pointer's jitter takes the keys' focus
    "no-bn01": ("return moved && !menu_pointer_far", "return 0 && !menu_pointer_far", "keys-last"),
    # the resting place kept after the pointer had the focus
    "rest-kept": ("\t\trest->rest_known = FALSE;\n\t\treturn FALSE;", "\t\treturn FALSE;", "keys-last"),
    # every move held back while the keys had the focus
    "all-held": ("return moved && !menu_pointer_far", "return moved || !menu_pointer_far", "keys-last"),
    # 4 units not far enough
    "far-off-by-one": ("dx * dx + dy * dy >= 16", "dx * dx + dy * dy > 16", "keys-last"),
}


def generated(control=None):
    source = read(SCREEN)
    code = structure(source, "menu_pointer_rest") + "\n\n" + "\n\n".join(
        function(source, name) for name in ("menu_pointer_far", "menu_pointer_rests"))
    if control:
        code = mutated(code, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_pointer_rest", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    status, output = run(build("menu_pointer_rest", generated(control)), NEGATIVE_CONTROLS[control][2])
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed: the test cannot see it"


def hooked(widget):
    return "if (menu_screen_pointer_rests(ui_mouse_menu(), pointer.x, pointer.y, pointer.moved != 0))\n\t\t\tpointer.moved = FALSE;\n\t\tif (pointer.moved)\n\t\t{\n\t\t\tui_mouse_hover_pending = TRUE;" in widget


def test_hover_dropped():
    assert hooked(read(WIDGET)), "ui_widget.c does not drop a resting pointer's hover"


def test_hover_dropped_negative_control():
    assert not hooked(mutated(read(WIDGET), "\t\t\tpointer.moved = FALSE;\n\t\tif (pointer.moved)", "\t\tif (pointer.moved)"))
