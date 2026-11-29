"""A <column kind="control"> in the tall layout (port/linux/game/menu_screen_tall.inc): where along a control's
segments or bar a click is, which of a bar's arrows it is on, whether segments fit, a control's place at 4:3 and
16:9 and its dimmed words."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
HELPERS = ("tall_control_span", "tall_control_segments_fit", "tall_control_thousandths", "tall_control_at",
           "tall_control_arrow", "tall_plate_dimmed")

CASES = ["thousandths", "span", "at", "arrow", "fit", "dimmed"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # a click past a place's right taken as on it
    "past-right": ("x < left || x >= left + width)", "x < left || x > left + width)", "thousandths"),
    # the place not moved at 16:9
    "span-unmoved": ("*left = (short)(row->control_x[column_index] + tall_wide(row->control_move[column_index], "
                     "grow != 0, FALSE));", "*left = row->control_x[column_index];", "span"),
    # the place not grown at 16:9
    "span-ungrown": ("*width = (short)(row->control_width[column_index] + tall_wide(grow, TRUE, FALSE));",
                     "*width = row->control_width[column_index];", "span"),
    # a bar's arrows taken as along it
    "bar-arrows-picked": ("\tif (control == MENU_TABLE_CONTROL_BAR)\n\t{\n\t\tleft = (short)(left + TALL_CONTROL_ARROW);",
                          "\tif (0)\n\t{\n\t\tleft = (short)(left + TALL_CONTROL_ARROW);", "at"),
    # a pip picked along as if it were segments
    "pip-picked": ("if (control != MENU_TABLE_CONTROL_SEGMENTS && control != MENU_TABLE_CONTROL_BAR)\n\t\treturn NONE;",
                   "if (control == MENU_TABLE_CONTROL_NONE)\n\t\treturn NONE;", "at"),
    # segments given a bar's arrows
    "segments-arrows": ("if (row->control[column_index] != MENU_TABLE_CONTROL_BAR)\n\t\treturn 0;",
                        "if (row->control[column_index] == MENU_TABLE_CONTROL_NONE)\n\t\treturn 0;", "arrow"),
    # the right arrow at the bar's far right only, not its whole room
    "right-arrow-narrow": ("if (x >= left + width - TALL_CONTROL_ARROW && x < left + width)",
                           "if (x == left + width - 1)", "arrow"),
    # a bar too narrow for its arrows still has them
    "narrow-arrows": ("if (width < 2 * TALL_CONTROL_ARROW)\n\t\treturn 0;", "", "arrow"),
    # one segment taken as a control
    "one-segment": ("if (count < 2 || count > MENU_TABLE_CHOICES)", "if (count < 1 || count > MENU_TABLE_CHOICES)",
                    "fit"),
    # a touchscreen's segments narrower than a tap
    "tap-unchecked": ("return !touch || whole / count >= TALL_CONTROL_TAP;", "return TRUE;", "fit"),
    # dimmed a third of the way, not two thirds
    "dim-third": ("+ 2 * ((TALL_PLATE_SEEN", "* 2 + ((TALL_PLATE_SEEN", "dimmed"),
}

def generated(control=None):
    source = read(TALL)
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", "\n\n".join(function(source, name) for name in HELPERS) + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_table_control", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_table_control", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
