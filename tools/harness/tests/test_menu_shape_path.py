"""A shape's outline as one closed path (menu_shape_path.c, which menu_shapes.c draws every one-path shape from):
arcs that close into a rounded box of the right area crossing itself nowhere; its turn (the signed area) and a path
round the other way turned, its corners kept; too few corners or none apart refused; a triangle closed into one
triangle, its offsets out and in about it; convex paths fanned and concave ones cut into triangles that make up
their area; offsets in and out along the sides, a spike's held to the mitre."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_shape_path.c"
HEADER = "port/linux/game/menu_shape_path.h"
CASES = ["rounded", "turn", "refused", "triangle", "concave", "offset"]
FUNCTIONS = ("menu_shape_path_point", "menu_shape_path_arc", "menu_shape_path_turn", "menu_shape_path_close",
             "menu_shape_path_offset", "menu_shape_path_inside", "menu_shape_path_triangles")

NEGATIVE_CONTROLS = {
    # (an arc of one chord: the box's corners cut, its area short)
    "arc-one-step": (("steps = steps < 1 ? 1 : steps > 32 ? 32 : steps;", "steps = 1;"), "rounded"),
    "never-turned": (("if (area < 0.0f)\n\t{", "if (area < -1e30f)\n\t{"), "turn"),
    "turn-negated": (("\treturn area;\n}", "\treturn -area;\n}"), "turn"),
    "turn-always-positive": (("\treturn area;\n}", "\treturn area != 0.0f ? 1.0f : 0.0f;\n}"), "turn"),
    "no-area-closed": (("if (fabsf(area) < 0.001f)\n\t\treturn 0;", ""), "refused"),
    "repeats-kept": (("if (path->count && fabsf(x - path->x[last]) < 0.001f", "if (0 && fabsf(x - path->x[last]) < 0.001f"),
                     "refused"),
    # (a concave path fanned as if convex: triangles across its notch, turned the wrong way)
    "always-fan": (("if (convex)\n\t{", "if (1)\n\t{"), "concave"),
    "offset-outward": (("nx0 = la > 0.0f ? -ay / la : -by / lb;\n\t\tny0 = la > 0.0f ? ax / la : bx / lb;\n\t\t"
                        "nx1 = lb > 0.0f ? -by / lb : nx0;\n\t\tny1 = lb > 0.0f ? bx / lb : ny0;",
                        "nx0 = la > 0.0f ? ay / la : by / lb;\n\t\tny0 = la > 0.0f ? -ax / la : -bx / lb;\n\t\t"
                        "nx1 = lb > 0.0f ? by / lb : nx0;\n\t\tny1 = lb > 0.0f ? -bx / lb : ny0;"), "offset"),
    "no-mitre": (("along = along > least ? along : least;", "along = along > 1e-6f ? along : 1e-6f;"), "offset"),
    "triangle-offset-flipped": (("x[index] = path->x[index] + (nx0 + nx1) * distance / along;\n\t\t"
                                 "y[index] = path->y[index] + (ny0 + ny1) * distance / along;",
                                 "x[index] = path->x[index] - (nx0 + nx1) * distance / along;\n\t\t"
                                 "y[index] = path->y[index] - (ny0 + ny1) * distance / along;"), "triangle"),
}


def generated(fault=None):
    source = read(SOURCE)
    code = read(HEADER) + "\n\n" + "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", "#include <math.h>\n\n" + code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_shape_path", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("menu_shape_path", generated(fault)), case)
    assert status == CHECK_FAILED, "the code with a fault (%s) passed '%s': %s" % (control, case, output)
