"""A folder tab's shape (port/linux/game/menu_shapes.c's menu_shape_folder_drawn, <tabs style="folder">): inside its
tab and its line, open at its foot, its sides meeting the line in square corners, its top corners round, and no piece
of its edge over another, so that the line and the current tab's outline are one shape."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_shapes.c"
FUNCTIONS = ("menu_shape_rectangle", "menu_shape_corner", "menu_shape_folder_drawn")

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the line run on under it: not open at its foot
    "folder-line-under": ("MIN(left, x0), y1 - edge, x0, y1, color, color);",
                          "MIN(left, x0), y1 - edge, x1, y1, color, color);"),
    # a side short of the foot: no square join with the line
    "folder-side-short": ("x0, y0 + radius, x0 + edge, y1, color, color);",
                          "x0, y0 + radius, x0 + edge, y1 - edge, color, color);"),
    # a square top: the top run to the tab's corners
    "folder-top-square": ("x0 + radius, y0, x1 - radius, y0 + edge, color, color);\n\tmenu_shape_rectangle(white, "
                          "NULL, pixels, x1 - edge,", "x0, y0, x1, y0 + edge, color, color);\n\tmenu_shape_rectangle("
                          "white, NULL, pixels, x1 - edge,"),
    # the line drawn twice over the right side
    "folder-overlap": ("x1, y1 - edge, MAX(right, x1), y1, color, color);",
                       "x1 - edge, y1 - edge, MAX(right, x1), y1, color, color);"),
}


def generated(fault=None):
    source = read(SOURCE)
    structure = re.search(r"^struct menu_shape_texture\n\{.*?^\};", source, re.M | re.S).group(0)
    code = structure + "\n\n" + "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault])
    return (("under_test.inc", code + "\n"),)


def test_folder():
    status, output = run(build("menu_shape_folder", generated()), "folder")
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    status, output = run(build("menu_shape_folder", generated(control)), "folder")
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed 'folder': the test cannot see it"
