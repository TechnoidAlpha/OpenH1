"""A <header glow="ce">'s title glow: menu_shapes.c's glow path (round out, mitred in, clockwise) and glow (a solid
core, bands fading out, nothing past the last distance), and menu_screen_tall.inc's glow box over the title's words."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SHAPES = "port/linux/game/menu_shapes.c"
PATH = "port/linux/game/menu_shape_path.c"
PATH_HEADER = "port/linux/game/menu_shape_path.h"
TALL = "port/linux/game/menu_screen_tall.inc"
CASES = ["glow-path", "glow-draw", "glow-box"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # the path rounded inside the box too, not mitred
    "inset-round": ("x[count] = distance >= 0.0f ? cx", "x[count] = distance >= -100.0f ? cx", "glow-path"),
    # the solid core left out
    "core-lost": ("if (index == 0 && d0 > -half)", "if (0)", "glow-draw"),
    # a band's colours the wrong way round: brighter out than in
    "band-reversed": ("pixel32 colors[4] = { c1, c1, c0, c0 };", "pixel32 colors[4] = { c0, c0, c1, c1 };",
                      "glow-draw"),
    # the glow's box as wide as the words unscaled
    "box-unscaled": ("(real)width * scale", "(real)width", "glow-box"),
}


def generated(control=None):
    shapes = read(SHAPES)
    tall = read(TALL)
    defines = "\n".join(re.findall(r"^#define (?:MENU_SHAPE_GLOW_\w+|TALL_TITLE_GLOW\w*) .*$", shapes + "\n" + tall,
                                   re.M))
    tables = "\n".join(re.search(r"^static real const " + name + r"\[.*?;$", tall, re.M | re.S).group(0)
                       for name in ("tall_title_glow_outset", "tall_title_glow_alpha"))
    code = "\n\n".join([read(PATH_HEADER), function(read(PATH), "menu_shape_path_turn"), defines, tables] +
                       [function(shapes, name) for name in
                        ("menu_shape_glow_path", "menu_shape_quad_turned", "menu_shape_glow")] +
                       [function(tall, "tall_title_glow_box")])
    if control:
        code = mutated(code, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_title_glow", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    status, output = run(build("menu_title_glow", generated(control)), NEGATIVE_CONTROLS[control][2])
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed: the test cannot see it"
