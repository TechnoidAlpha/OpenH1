"""A shape cut to a scrolled table's rows window: its quadrilaterals cut to the band, faded in from nothing at an end
they are scrolled part past, turning as they did, and nothing drawn past the band."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_shape_band.c"
HEADER = "port/linux/game/menu_shape_band.h"
CASES = ["inside", "cut", "outside", "fade", "fade-high", "turn", "short", "slant"]
FUNCTIONS = ("menu_shape_band_between", "menu_shape_band_faded", "menu_shape_band_side", "menu_shape_band_cut",
             "menu_shape_band_split")

NEGATIVE_CONTROLS = {
    # (the band's high end not cut)
    "no-high-cut": (("n = menu_shape_band_cut(px[pieces], py[pieces], pc[pieces], n, to, 0);", ""), "cut"),
    # (the low fade's alpha not taken from how far in)
    "no-fade": (("(py[pieces][index] - low) / fade_low", "1.0f"), "fade"),
    "fade-colour": (("return (color & 0x00FFFFFFUL) |", "return (color & 0x00FF00FFUL) |"), "fade"),
    "high-fade-reversed": (("(high - py[pieces][index]) / fade_high", "1.0f - (high - py[pieces][index]) / fade_high"),
                           "fade-high"),
    # (the corners kept the wrong way round, the piece turned)
    "turned": (("out_x[made] = x[index] + (x[next] - x[index]) * along;",
                "out_x[made] = x[next] + (x[index] - x[next]) * along;"), "slant"),
    "outside-drawn": (("if (n < 3)\n\t\t\tcontinue;", ""), "outside"),
    "no-share": (("fade_low *= part;", ""), "short"),
}


def generated(fault=None):
    source = read(SOURCE)
    header = read(HEADER)
    code = header + "\n\n" + "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_shape_band", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("menu_shape_band", generated(fault)), case)
    assert status == CHECK_FAILED, "the code with a fault (%s) passed '%s': %s" % (control, case, output)
