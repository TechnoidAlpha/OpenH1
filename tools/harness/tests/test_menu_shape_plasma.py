"""A plate's fill="plasma" (port/linux/game/menu_shapes.c, port/linux/game/menu_screen_tall.inc): the plasma's maps
drifting in step with the engine's focused list item, a flat fill where the map has no plasma map, and the plasma on
a table's focused plate and a panel's alone."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run  # noqa: E402

SHAPES = "port/linux/game/menu_shapes.c"
TALL = "port/linux/game/menu_screen_tall.inc"
SCREENS = "port/linux/include/menu_screens.h"
WIDGET = "source/interface/ui_widget.c"
CASES = ["offsets", "ready", "plate"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # the two maps' wraps swapped
    "wraps-swapped": ("index < 2 ? wrapped * 311.0f : -wrapped * 201.0f",
                      "index < 2 ? wrapped * 201.0f : -wrapped * 311.0f", "offsets"),
    # the second map drifting the first's way
    "drift-unturned": ("-wrapped * 201.0f", "wrapped * 201.0f", "offsets"),
    # a pace not the engine's
    "pace-off": ("0.026795285f, 0.035536603f", "0.026795285f, 0.0355f", "offsets"),
    # the plasma drawn with the map missing: no flat fill to fall back to
    "no-fallback": ("return plasma && map_index != NONE && bitmaps > 0;", "return plasma;", "ready"),
    # the plasma drawn where it was not asked for
    "unasked": ("return plasma && map_index != NONE && bitmaps > 0;",
                "return map_index != NONE && bitmaps > 0;", "ready"),
    # every plate of fill=plasma under the plasma, resting ones too
    "resting-plasma": ("return focused && fill == MENU_SCREEN_FILL_PLASMA;",
                       "return fill == MENU_SCREEN_FILL_PLASMA;", "plate"),
}


def generated(control=None):
    shapes, tall = read(SHAPES), read(TALL)
    if control:
        before, after = NEGATIVE_CONTROLS[control][:2]
        if before in tall:
            tall = mutated(tall, before, after)
        else:
            shapes = mutated(shapes, before, after)
    code = [enum_with(read(SCREENS), "MENU_SCREEN_FILL_PLASMA"),
            function(read(WIDGET), "compute_offset_coordinate"),
            function(shapes, "menu_shape_plasma_offsets"),
            function(shapes, "menu_shape_plasma_ready"),
            function(tall, "tall_plate_plasma")]
    return (("under_test.inc", "\n\n".join(code) + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_shape_plasma", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_shape_plasma", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
