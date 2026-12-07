"""A control cell's marks' shapes (port/linux/game/menu_shapes.c, a cell's opens in a column with arrows="..."): a
page's triangle filled inside its corners, its rim blended about them, turned back where its corners turn the other
way; a change's revert loop one path, open at its top left with its head there pointing left, filled about as much as
a three-quarter ring and its head; a table's pin mark one path, a round head and a point below it whose sides
touch the head."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_shapes.c"
PATH = "port/linux/game/menu_shape_path.c"
HEADER = "port/linux/game/menu_shape_path.h"
PATH_FUNCTIONS = ("menu_shape_path_point", "menu_shape_path_arc", "menu_shape_path_turn", "menu_shape_path_close",
                  "menu_shape_path_offset", "menu_shape_path_inside", "menu_shape_path_triangles")
FUNCTIONS = ("menu_shape_quad_turned", "menu_shape_strip", "menu_shape_path_draw", "menu_shape_triangle",
             "menu_shape_revert_path", "menu_shape_pin_path")

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the fill out to the rim's outer side, not in from the outline
    "fill-outside": ("menu_shape_path_offset(path, edged ? edge - 0.5f : 0.5f, ax, ay);",
                     "menu_shape_path_offset(path, edged ? edge - 0.5f : -0.5f, ax, ay);", "triangle"),
    # a path turned against the rectangles' left so: its offsets the wrong way
    "close-unturned": ("\tif (area < 0.0f)\n", "\tif (0)\n", "triangle"),
    # the loop closed all round
    "revert-closed": ("menu_shape_path_arc(path, x, y, r + 0.5f * w, -quarter, 2.0f * quarter);\n"
                      "\tmenu_shape_path_arc(path, x, y, r - 0.5f * w, 2.0f * quarter, -quarter);",
                      "menu_shape_path_arc(path, x, y, r + 0.5f * w, -quarter, 3.0f * quarter);\n"
                      "\tmenu_shape_path_arc(path, x, y, r - 0.5f * w, 3.0f * quarter, -quarter);", "revert"),
    # the loop's head gone
    "revert-headless": ("\tmenu_shape_path_point(path, x - 1.5f * wing, y - r);\n", "", "revert"),
    # the loop's head pointing right
    "revert-head-right": ("menu_shape_path_point(path, x - 1.5f * wing, y - r);",
                          "menu_shape_path_point(path, x + 1.5f * wing, y - r);", "revert"),
    # the pin a plain round: its point gone
    "pin-pointless": ("\tmenu_shape_path_point(path, x, y + 2.0f * r);\n", "", "pin"),
    # the pin's point's sides cutting into its head, not tangent
    "pin-untangent": ("side = 2.0f * quarter / 3.0f;", "side = quarter / 3.0f;", "pin"),
}


def generated(fault=None):
    source = read(SOURCE)
    path = read(PATH)
    code = read(HEADER) + "\n\n" + "\n\n".join([function(path, name) for name in PATH_FUNCTIONS] +
                                                [function(source, name) for name in FUNCTIONS])
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", ["triangle", "revert", "pin"])
def test_case(case):
    status, output = run(build("menu_shape_marks", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_shape_marks", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
