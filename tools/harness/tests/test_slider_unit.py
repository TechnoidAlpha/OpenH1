"""A slider's number shows its unit (port/linux/game/menu_functions.c's settings_slider_unit_add and
settings_slider_text, R648): "100%", "90\u00b0", "-5.0 cm"; the color filter's strength in percent."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_functions.c"
SETTINGS_SOURCE = "tools/port_settings.py"
CASES = ["next_to", "apart", "small"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # every unit a space apart
    "all-apart": ("boolean next_to = unit[0] == '%' || ", "boolean next_to = 0 && ", "next_to"),
    # the degree sign a space apart
    "degrees-apart": ("|| ((unsigned char)unit[0] == 0xC2 && (unsigned char)unit[1] == 0xB0)", "", "next_to"),
    # no space before cm
    "cm-next-to": ('next_to ? "" : " "', '""', "apart"),
    # written past a small buffer
    "overflow": ("size > length ? size - length : 0", "32", "small"),
}


def generated(fault=None):
    code = function(read(SOURCE), "settings_slider_unit_add")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("slider_unit", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("slider_unit", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


# the slider's number takes its unit, and the filter's strength has one
USES = "settings_slider_unit_add(text, size, slider->unit);"
FILTER = 'COLOR_FILTER_STRENGTHS = Slider(0, 100, 5, 0, 100, whole=True, unit="%")'


def test_units_shown():
    assert USES in function(read(SOURCE), "settings_slider_text"), "a slider's number drops its unit"
    assert FILTER in read(SETTINGS_SOURCE), "FILTER STRENGTH has no unit"


def test_negative_control_units():
    faulty = read(SOURCE).replace(USES, "")
    assert USES not in function(faulty, "settings_slider_text"), "the number without its unit passed"
    faulty = read(SETTINGS_SOURCE).replace(', unit="%")', ")")
    assert FILTER not in faulty, "the filter's strength without its unit passed: the test cannot see it"
