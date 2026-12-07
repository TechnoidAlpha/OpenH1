"""A <column kind="control"> in the tall layout (port/linux/game/menu_screen_tall.inc): where along a control's
segments or bar a click is, which of a bar's arrows it is on, whether segments fit, a control's place at 4:3 and
16:9 and its dimmed words; a column's arrows (arrows="..."): which values have them, where a click on them is, and
each arrow's frame and strength; a mark in their place (a cell's opens): where it is, and no arrows to click."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
HELPERS = ("tall_control_span", "tall_control_segments_fit", "tall_control_thousandths", "tall_control_at",
           "tall_control_arrow", "tall_control_spins", "tall_spin_words_room", "tall_arrows_look", "tall_mark_box", "tall_control_click_focuses",
           "tall_plate_dimmed")

CASES = ["thousandths", "span", "at", "arrow", "spin", "spins", "look", "marks", "fit", "dimmed", "click-focuses"]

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
    "bar-arrows-picked": ("\tif (control == MENU_TABLE_CONTROL_BAR)\n\t{\n\t\tleft = (short)(left + room);",
                          "\tif (0)\n\t{\n\t\tleft = (short)(left + room);", "at"),
    # a pip picked along as if it were segments
    "pip-picked": ("if (control != MENU_TABLE_CONTROL_SEGMENTS && control != MENU_TABLE_CONTROL_BAR)\n\t\treturn NONE;",
                   "if (control == MENU_TABLE_CONTROL_NONE)\n\t\treturn NONE;", "at"),
    # segments given a bar's arrows
    "segments-arrows": ("if (row->control[column_index] != MENU_TABLE_CONTROL_BAR && !row->control_spin[column_index])",
                        "if (row->control[column_index] == MENU_TABLE_CONTROL_NONE)", "arrow"),
    # the right arrow at the bar's far right only, not its whole room
    "right-arrow-narrow": ("if (x >= left + width - room && x < left + width)",
                           "if (x == left + width - 1)", "arrow"),
    # a bar too narrow for its arrows still has them
    "narrow-arrows": ("if (width < 2 * room)\n\t\treturn 0;", "", "arrow"),
    # a bar between picture arrows keeping words' arrows' room
    "spin-room-ignored": ("short room = (short)(row->control_spin[column_index] ? TALL_ARROWS_ROOM : TALL_CONTROL_ARROW);\n"
                          "\n\tif (row->control[column_index] != MENU_TABLE_CONTROL_BAR",
                          "short room = TALL_CONTROL_ARROW;\n\n\tif (row->control[column_index] != MENU_TABLE_CONTROL_BAR",
                          "spin"),
    # words between arrows given no halves
    "spin-no-halves": ("return (short)(x < left || x >= left + width ? 0 : x < left + width / 2 ? -1 : 1);",
                       "return 0;", "spin"),
    # segments drawn between arrows
    "spin-segments": ("if (control == MENU_TABLE_CONTROL_SEGMENTS || whole <= 2 * TALL_ARROWS_ROOM)",
                      "if (whole <= 2 * TALL_ARROWS_ROOM)", "spins"),
    # a column without arrows given them
    "spin-unasked": ("\tif (!arrows)\n\t\treturn control == MENU_TABLE_CONTROL_NONE && words &&\n",
                     "\tif (!arrows && 0)\n\t\treturn control == MENU_TABLE_CONTROL_NONE && words &&\n", "spins"),
    # a mark in a column without arrows dropped (P11: the changes pop-up's revert loop gone)
    "mark-dropped": ("\t\treturn control == MENU_TABLE_CONTROL_NONE && words &&", "\t\treturn FALSE &&", "spins"),
    # a page's mark at the right of a column without arrows
    "page-mark-right": ("(opens == MENU_TABLE_OPENS_LIST || opens == MENU_TABLE_OPENS_REVERT)",
                        "(opens != MENU_TABLE_OPENS_NONE)", "spins"),
    # the words right-aligned at the mark, not centred (P11)
    "words-on-mark": ("return (short)MAX(whole - 2 * TALL_ARROWS_ROOM, 0);", "return (short)MAX(whole - TALL_ARROWS_ROOM, 0);",
                      "spins"),
    # a cell of no words given arrows
    "spin-empty": ("return control == MENU_TABLE_CONTROL_BAR || words;", "return TRUE;", "spins"),
    # the arrow at its limit not dimmed
    "limit-bright": ("return limit == side || hover == -side ? shown / 3 : shown;", "return hover == -side ? shown / 3 : shown;",
                     "look"),
    # a mark's value still stepped by its halves
    "mark-steps": ("if (row->control_spin[column_index] && row->control_opens[column_index] != MENU_TABLE_OPENS_NONE)\n"
                   "\t\treturn 0;", "", "marks"),
    # a page's mark at the right
    "page-right": ("\t\t*left = x0;\n\t\t*right = x0 + TALL_ARROWS_WIDTH;",
                   "\t\t*left = x1 - TALL_ARROWS_WIDTH;\n\t\t*right = x1;", "marks"),
    # a burger as narrow as an arrow
    "burger-narrow": ("*left = x1 - TALL_MARK_BURGER_WIDTH;", "*left = x1 - TALL_ARROWS_WIDTH;", "marks"),
    # a mark where there is none
    "mark-none": ("*left = x1 - TALL_ARROWS_HEIGHT;\n\t\t*right = x1;\n\t\treturn TRUE;\n\t}\n\treturn FALSE;",
                  "*left = x1 - TALL_ARROWS_HEIGHT;\n\t\t*right = x1;\n\t\treturn TRUE;\n\t}\n\treturn TRUE;", "marks"),
    # the arrow under the pointer not lit over the focus
    "hover-unlit": ("*frame = (short)(hover ? hover == side : focused);", "*frame = (short)focused;", "look"),
    # one segment taken as a control
    "one-segment": ("if (count < 2 || count > MENU_TABLE_CHOICES)", "if (count < 1 || count > MENU_TABLE_CHOICES)",
                    "fit"),
    # a touchscreen's segments narrower than a tap
    "tap-unchecked": ("return !touch || whole / count >= TALL_CONTROL_TAP;", "return TRUE;", "fit"),
    # dimmed a third of the way, not two thirds
    "dim-third": ("+ 2 * ((TALL_PLATE_SEEN", "* 2 + ((TALL_PLATE_SEEN", "dimmed"),
    # a click off a bar runs the row's A, as before (P27)
    "label-steps": ("return control == MENU_TABLE_CONTROL_BAR && !side && pick == NONE;", "return FALSE;",
                    "click-focuses"),
    # a click along the bar only focuses
    "bar-unpicked": ("&& !side && pick == NONE;", "&& !side;", "click-focuses"),
    # a click on an arrow only focuses
    "arrows-dead": ("&& !side && pick == NONE;", "&& pick == NONE;", "click-focuses"),
    # every control's label click only focuses
    "any-control": ("return control == MENU_TABLE_CONTROL_BAR && !side", "return control != MENU_TABLE_CONTROL_NONE && !side",
                    "click-focuses"),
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
