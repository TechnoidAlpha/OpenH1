"""A <table indent=>'s labels under a heading (menu_screen_tall.inc's tall_row_in and tall_rows_indent: a heading's words back over the pin marks' room, the strong
cells' words, pills and locks of the rows under a heading the indent past them, nothing else) and a <panel scale=>'s text (tall_panel_text_scale, and
menu_screens.c's scale_read of the attribute)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
SCREENS = "port/linux/src/menu_screens.c"
CASES = ["rows-indent", "row-in", "panel-scale", "scale-read"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # every column's words moved, not only the labels
    "all-columns": ("block->cell != MENU_SCREEN_CELL_STRONG", "block->cell < 0", "rows-indent"),
    # the rows not under a heading moved too
    "not-moved": ("if (!row->in)", "if (1)", "rows-indent"),
    # a label's pill left where it was
    "pill-left": ("tall_indent_by(row->badge[column_index], row->in);", "", "rows-indent"),
    # a heading moved past the pins' room with the labels
    "heading-past-pins": ("\t\treturn 0;\n\treturn (short)(under", "\t\treturn pin_room;\n\treturn (short)(under", "row-in"),
    # the pins' room and the indent both before a label under a heading
    "pins-and-indent": ("under && indent ? indent : pin_room", "under && indent ? indent + pin_room : pin_room", "row-in"),
    # a label not past its pin mark: the split's columns moved right instead (P1)
    "label-on-pin": ("indent ? indent : pin_room", "indent ? indent : 0", "row-in"),
    # a pin mark at its label's words, not the pins' room before them
    "pin-on-label": ("return (short)(in - TALL_PLATE_PIN_ROOM);", "return in;", "row-in"),
    # a table of pins and no indent left as placed
    "no-indent-unmoved": ("tall->table && index <", "tall->table && tall->table->indent && index <", "rows-indent"),
    # a panel's headings drawn smaller too
    "heading-scaled": ("line->block->kind != MENU_SCREEN_PANEL_TEXT || ", "", "panel-scale"),
    # a scale past 1 taken
    "scale-unbounded": ("scale <= 1.0", "scale <= 9.0", "scale-read"),
}


def generated(control=None):
    tall = read(TALL)
    code = "\n\n".join([function(tall, name) for name in
                        ("tall_indent_by", "tall_row_in", "tall_pin_in", "tall_rows_indent", "tall_panel_text_scale")] +
                       [function(read(SCREENS), "scale_read")])
    if control:
        code = mutated(code, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_table_indent", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    status, output = run(build("menu_table_indent", generated(control)), NEGATIVE_CONTROLS[control][2])
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed: the test cannot see it"
