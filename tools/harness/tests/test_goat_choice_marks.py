"""GOAT Settings' choice pop-up's marks (port/linux/game/goat_settings.inc's goat_choices_cell and goat_swatch;
port/linux/game/menu_screen_tall.inc's swatch), as pre-PR af62ba7bd's: the default value has a DEFAULT pill, and each
shield color a swatch of its own color before its words, the words moved past it."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
TALL = "port/linux/game/menu_screen_tall.inc"
CASES = ["swatch", "clamped"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # red and blue swapped
    "swapped": ("PIN(red * 255.0f", "PIN(blue * 255.0f", "swatch"),
    # no alpha: an invisible swatch
    "clear": (" << 8 | 0xFFUL;", " << 8;", "swatch"),
    # out-of-range channels wrap
    "unclamped": ("(unsigned long)PIN(green * 255.0f + 0.5f, 0.0f, 255.0f)", "(unsigned long)(green * 255.0f + 0.5f)",
                  "clamped"),
}
# the marks the source must give, and a fault each that must lose them
SOURCE_CONTROLS = {
    "no-default": (SOURCE, "halo_menus_utf16(GOAT_DEFAULT_BADGE, cell->badge", "(void)(GOAT_DEFAULT_BADGE, cell->badge"),
    "no-shield": (SOURCE, "cell->swatch = goat_swatch(", "(void)goat_swatch("),
    "words-under": (TALL, "tall_indent_by(row->text[column_index], TALL_SWATCH_ROOM);", ";"),
}
SOURCE_MARKS = {
    "no-default": "halo_menus_utf16(GOAT_DEFAULT_BADGE, cell->badge",
    "no-shield": "cell->swatch = goat_swatch(",
    "words-under": "tall_indent_by(row->text[column_index], TALL_SWATCH_ROOM);",
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_swatch")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_choice_marks", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_choice_marks", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


@pytest.mark.parametrize("mark", SOURCE_MARKS)
def test_source_mark(mark):
    path, old, new = SOURCE_CONTROLS[mark]
    source = read(path)
    assert SOURCE_MARKS[mark] in source, mark
    assert SOURCE_MARKS[mark] not in mutated(source, old, new), f"the fault ({mark}) left the mark: the test is blind"
