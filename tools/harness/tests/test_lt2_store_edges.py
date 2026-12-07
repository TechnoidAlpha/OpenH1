"""lt2's bake's edges (port/linux/vulkan/xgpu_vulkan_rt.c's rt_store_edges): each triangle's edge joined to the one
across it, by its corners welded by place, where the surface goes on smoothly (the stitch's table,
lt/lt2_bake_stitch.comp)."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

SOURCE = "port/linux/vulkan/xgpu_vulkan_rt.c"
CASES = ["split", "winding", "crease", "hard", "three", "fan"]
FUNCTIONS = ["rt_store_unfold", "rt_store_weld_order", "rt_store_edge_order", "rt_store_face", "rt_store_edges"]

CONTROLS = {
    # the corners by vertex, not welded by place: a split vertex's edge a border
    "by-vertex": (("weld_of[welds[k].vertex] = distinct;", "weld_of[welds[k].vertex] = welds[k].vertex;"), "split"),
    # the faces' angle not asked: the floor stitched to the wall
    "no-crease": (("fx[0] * fy[0] + fx[1] * fy[1] + fx[2] * fy[2] >= RT_STORE_STITCH_FACE_COS", "1"), "crease"),
    # the edges' direction taken as always opposite
    "direction": (("int same = weld_of[x0] == weld_of[y0];", "int same = 0;"), "winding"),
}


def generated(fault=None):
    source = read(SOURCE)
    decls = "".join(re.findall(r"^#define RT_STORE_(?:EDGE_NONE|WELD|STITCH_FACE_COS|STITCH_NORMAL_COS)\b[^\n]*\n",
                               source, re.M))
    decls += "\n".join(structure(source, name) for name in ("rt_store_weld", "rt_store_edge")) + "\n"
    code = "\n".join(function(source, name) for name in FUNCTIONS) + "\n"
    if fault:
        code = mutated(code, *fault)
    return (("decls.inc", decls), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("lt2_store_edges", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", sorted(CONTROLS))
def test_negative_control(control):
    fault, case = CONTROLS[control]
    status, output = run(build("lt2_store_edges", generated(fault)), case)
    assert status == CHECK_FAILED, output
