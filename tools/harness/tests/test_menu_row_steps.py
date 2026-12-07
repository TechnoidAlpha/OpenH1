"""A table's rows take left and right (menu_screen_tall.inc's tall_row_widget and tall_table_steps, blocks.xml's
screens/step_row): with display.goat_menus a table with a left or right action gets rows whose left and right run
the screen's, the plain row left as it was."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
BLOCKS = "port/assets/menus/screens/blocks.xml"
FUNCTIONS = ("tall_row_widget", "tall_table_steps")

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a table that steps given the plain row
    "plain-row": ('steps ? "step_row" : "row"', '"row"', "widget"),
    # a table of plates' rows the stock pictured ones (the CHANGES pop-up's bright focus, P11)
    "plate-pictured": ('plates ? "plate_row" : ', "", "widget"),
    # every row a plate's, a plain table's too
    "plain-plate": ('steps ? "step_row" : "row"', '"plate_row"', "widget"),
    # a table with right alone left without steps
    "left-only": ("(tall->table->left_action || tall->table->right_action)", "tall->table->left_action", "steps"),
    # the rows that step with display.goat_menus off too
    "always-on": ('&&\n\t\tconfig_boolean("display.goat_menus")', "", "steps"),
}


def generated(fault=None):
    source = read(SOURCE).replace("\r\n", "\n")
    code = "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


def widget_events(blocks, name):
    found = re.search(r'<widget name="screens/' + name + r'"[^>]*>(.*?)</widget>', blocks, re.S)
    assert found, f"blocks.xml has no screens/{name}"
    return dict(re.findall(r'<on event="(\w+)" run="([^"]+)"/>', found.group(1)))


def check_rows(blocks):
    step = widget_events(blocks, "step_row")
    row = widget_events(blocks, "row")
    assert step.get("left") == "port screen left" and step.get("right") == "port screen right", step
    assert "left" not in row and "right" not in row, "the plain row is the stock one: no left nor right"
    assert {key: value for key, value in step.items() if key not in ("left", "right")} == row, \
        "the row that steps does all the plain row does"


@pytest.mark.parametrize("case", ["widget", "steps"])
def test_case(case):
    status, output = run(build("menu_row_steps", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_row_steps", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def rows_by_widget(tall):
    """the rows are made from tall_row_widget, by tall->plates alone (no join, P11)"""
    return "tall_tag(tall_row_widget(laned, touch, tall->plates," in function(tall, "tall_build_table")


def test_rows_by_widget():
    assert rows_by_widget(read(SOURCE).replace("\r\n", "\n")), "tall_build_table's rows not from tall_row_widget"


def test_rows_by_widget_negative_control():
    tall = read(SOURCE).replace("\r\n", "\n")
    assert not rows_by_widget(mutated(tall, "tall_row_widget(laned, touch, tall->plates,",
                                      "tall_row_widget(laned, touch, tall->plates && tall->table->join,"))


def test_rows():
    check_rows(read(BLOCKS).replace("\r\n", "\n"))


def test_rows_negative_control():
    # (the row that steps without its right)
    blocks = read(BLOCKS).replace("\r\n", "\n")
    step = re.search(r'<widget name="screens/step_row".*?</widget>', blocks, re.S).group(0)
    blocks = blocks.replace(step, mutated(step, '\t\t<on event="right" run="port screen right"/>\n', ""))
    with pytest.raises(AssertionError):
        check_rows(blocks)
