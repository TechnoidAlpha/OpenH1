"""A table of join="panel"'s focused plate and the panel as one shape: one closed path round both, crossing itself
nowhere, the tab's top and foot meeting the panel's edge square or its corner's curve, its inside cut into triangles
that make up its whole area; refused where the tab cannot join; the join only where asked and ready; and which of the
two widgets is drawn first (the one that draws the shape)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_shape_path.c"
HEADER = "port/linux/game/menu_shape_path.h"
TALL = "port/linux/game/menu_screen_tall.inc"
BLOCKS = "port/assets/menus/screens/blocks.xml"
SCREENS = "port/linux/include/menu_screens.h"
CASES = ["closed", "corner-meet", "triangles", "refused", "ready", "order", "grow", "row"]
FUNCTIONS = ("menu_shape_path_point", "menu_shape_path_arc", "menu_shape_path_turn", "menu_shape_path_close",
             "menu_shape_path_offset", "menu_shape_path_inside", "menu_shape_path_triangles", "menu_shape_path_tab_panel")
TALL_FUNCTIONS = ("tall_join_ready", "tall_drawn_before", "tall_plate_grow", "tall_row_widget")

NEGATIVE_CONTROLS = {
    # (the tab's top run to the panel's corner, not its side)
    "top-to-corner": (("menu_shape_path_arc(path, x0 - f, fy, f, quarter, 0.0f);", ""), "closed"),
    # (the tangent case's meeting point not taken from the corner's curve)
    "no-corner-meet": (("float fx = cx - sqrtf(reach > 0.0f ? reach : 0.0f);\n\t\tfloat at = atan2f(cy - fy, cx - fx);"
                        "\n\n\t\tmenu_shape_path_arc(path, fx, fy, f, quarter, at);",
                        "float fx = x0;\n\t\tfloat at = atan2f(cy - fy, cx - fx);"
                        "\n\n\t\tmenu_shape_path_arc(path, fx, fy, f, quarter, at);"), "corner-meet"),
    "tab-not-rounded": (("menu_shape_path_arc(path, tab_x0 + rt, tab_y0 + rt, rt, 2.0f * quarter, 3.0f * quarter);",
                         "menu_shape_path_point(path, tab_x0, tab_y0);"), "closed"),
    # (a concave path fanned as if convex: triangles turned the wrong way)
    "always-fan": (("if (convex)\n\t{", "if (1)\n\t{"), "triangles"),
    "tab-above-joined": (("if (tab_y0 < y0 ||", "if ("), "refused"),
    "touch-joined": (("&& !touch ", "&& 1 "), "ready"),
    "lanes-joined": (("lanes < 2", "lanes < 3"), "ready"),
    # (siblings taken in turn the wrong way)
    "order-reversed": (("for (a = a_under->next; a; a = a->next)\n\t{\n\t\tif (a == b_under)",
                        "for (a = b_under->next; a; a = a->next)\n\t{\n\t\tif (a == a_under)"), "order"),
    "outer-last": (("return b && !a_under && b_under;", "return b && a_under && !b_under;"), "order"),
    # (the focused plate its row's size, as the split had it: P3)
    "plate-not-grown": (("*y0 -= edge;", ""), "grow"),
    "plate-grown-twice": (("*y1 += edge;", "*y1 += 2.0f * edge;"), "grow"),
    # (a table of plates' rows the stock pictured row: the CHANGES pop-up's bright focus, P11)
    "plate-row-pictured": (('plates ? "plate_row" : steps', 'steps'), "row"),
    # (every row a plate's, a plain table's too)
    "plain-row-plate": (('plates ? "plate_row" : steps ? "step_row" : "row"', '"plate_row"'), "row"),
}


def rows_by_widget(tall):
    """the rows are made from tall_row_widget, by tall->plates alone (no join, P11)"""
    return "tall_tag(tall_row_widget(laned, touch, tall->plates," in function(tall, "tall_build_table")


def test_rows_by_widget():
    assert rows_by_widget(read(TALL)), "tall_build_table does not make its rows from tall_row_widget (P11)"


def test_rows_by_widget_negative_control():
    tall = read(TALL)
    assert not rows_by_widget(mutated(tall, "tall_row_widget(laned, touch, tall->plates,",
                                      "tall_row_widget(laned, touch, tall->plates && tall->table->join,"))


def joined_grown(tall):
    """tall_join's tab grown as a focused plate (all but its joined right), and the plain focused plate grown"""
    join = function(tall, "tall_join")
    draw = function(tall, "tall_plate_draw")
    return ("tall_plate_grow(TALL_PLATE_EDGE, &tab_x0, &tab_y0, &joined_x1, &tab_y1);" in join and
            "tab_x1 = tab_x0 + (real)tall_width(tall, focused);" in join and
            "tall_plate_grow(edge, &plate_x0, &plate_y0, &plate_x1, &plate_y1);" in draw)


def test_focused_plates_grown():
    assert joined_grown(read(TALL)), "tall_join or tall_plate_draw does not grow the focused plate (P3)"


def test_focused_plates_grown_negative_control():
    tall = read(TALL)
    assert not joined_grown(mutated(tall, "tall_plate_grow(TALL_PLATE_EDGE, &tab_x0", "(void)(TALL_PLATE_EDGE, &tab_x0"))


def generated(fault=None):
    source = read(SOURCE)
    tall = read(TALL)
    code = read(HEADER) + "\n\n" + "\n\n".join(function(source, name) for name in FUNCTIONS)
    code += "\n\n" + enum_with(read(SCREENS), "MENU_SCREEN_JOIN_PANEL")
    code += "\n\n" + "\n\n".join(function(tall, name) for name in TALL_FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", "#include <math.h>\n\n" + code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_tab_panel", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("menu_tab_panel", generated(fault)), case)
    assert status == CHECK_FAILED, "the code with a fault (%s) passed '%s': %s" % (control, case, output)


def check_plate_row(blocks):
    found = re.search(r'<widget name="screens/plate_row"[^>]*>(.*?)</widget>', blocks, re.S)
    assert found, "blocks.xml has no screens/plate_row"
    events = dict(re.findall(r'<on event="(\w+)" run="([^"]+)"/>', found.group(1)))
    assert events.get("left") == "port screen left" and events.get("right") == "port screen right", events
    assert events.get("a") == "port screen do", events


def test_plate_row_steps():
    check_plate_row(read(BLOCKS).replace("\r\n", "\n"))


def test_plate_row_negative_control():
    # (the joined row without its right: left and right did nothing on it)
    blocks = read(BLOCKS).replace("\r\n", "\n")
    row = re.search(r'<widget name="screens/plate_row".*?</widget>', blocks, re.S).group(0)
    blocks = blocks.replace(row, mutated(row, '\t\t<on event="right" run="port screen right"/>\n', ""))
    with pytest.raises(AssertionError):
        check_plate_row(blocks)
