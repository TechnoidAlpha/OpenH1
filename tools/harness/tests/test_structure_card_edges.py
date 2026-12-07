"""The real card_fix and side_moved (port/linux/game/structure_card_edges.c): a structure light card whose texture
coordinates reach the next picture of its atlas (a50's lobby discs) has the side moved into the gap between them, to
a dark line where there is no gap, and a side cleared once another has left a neighbour's column; a card's own
picture or frame at its edge, a card fixed before and a tiling card are kept."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

CASES = ["neighbour-beside", "wide-gap", "dark-line-below", "after-the-other-side", "own-picture-kept",
         "own-frame-kept", "fixed-again-the-same", "tiling-kept"]

CONSTANTS = ("STRUCTURE_CARD_LIT", "STRUCTURE_CARD_BLACK", "STRUCTURE_CARD_DARK", "STRUCTURE_CARD_REACH",
             "STRUCTURE_CARD_GAP_INSET", "STRUCTURE_CARD_SMALLEST", "STRUCTURE_CARD_MAP_SLACK",
             "STRUCTURE_CARD_PASSES")

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    "one-pass": (("for (pass = 0; pass < STRUCTURE_CARD_PASSES; pass++)", "for (pass = 0; pass < 1; pass++)"),
                 "after-the-other-side"),
    "no-continuation": (("first - 2 * step, across0, across1)) < STRUCTURE_CARD_LIT)",
                         "first - 2 * step, across0, across1)) < 0)"), "own-frame-kept"),
    "no-dark-line": (("else if (darkest_line != NONE && darkest <= STRUCTURE_CARD_DARK",
                      "else if (0 && darkest_line != NONE && darkest <= STRUCTURE_CARD_DARK"), "dark-line-below"),
    "no-inset-cap": (("target = high ? MAX(target, (real)outer + 0.5f - STRUCTURE_CARD_GAP_INSET) :",
                      "target = high ? target :"), "wide-gap"),
}


def generated(fault=None):
    source = read("port/linux/game/structure_card_edges.c")
    config = "".join(line + "\n" for line in source.splitlines()
                     if line.startswith("#define") and line.split()[1] in CONSTANTS)
    code = "\n\n".join([structure(source, "structure_card_map"), structure(source, "structure_card_atlas"),
                        structure(source, "structure_card_vertex")] +
                       [function(source, name) for name in ("texel", "line_brightest", "edge_brightest", "side_moved",
                                                            "card_fix")])
    if fault:
        code = mutated(code, *fault)
    return (("config.inc", config), ("under_test.inc", code + "\n"))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("structure_card_edges", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("structure_card_edges", generated(fault)), case)
    assert status == CHECK_FAILED, f"structure_card_edges with a fault ({control}) passed '{case}': the test cannot see it"
