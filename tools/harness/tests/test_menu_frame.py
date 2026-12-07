"""A tall screen's frame of band= and foot= (port/linux/game/menu_screen_tall.inc): the band and all under it moved
down by the band's line's move, the bar and the rows' and panel's foot up by the footer's, and the frame's pieces
down the screen, each meeting the next."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
HELPERS = ("tall_frame_drop", "tall_frame_lift", "tall_frame_pieces")

CASES = ["drop", "lift", "ce", "band-only", "foot-only", "foot-set"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # the band moved by its line, not by its line's move
    "drop-whole": ("return band > TALL_BAND ? (short)(band - TALL_BAND) : 0;", "return band;", "drop"),
    # an unset footer taken as a footer at 0, the bar lifted off the screen
    "lift-unset": ("return foot > 0 && foot < TALL_FOOT ?", "return foot < TALL_FOOT ?", "lift"),
    # the lift the wrong way round
    "lift-reversed": ("(short)(TALL_FOOT - foot)", "(short)(foot - TALL_FOOT)", "lift"),
    # the footer's band to the screen's foot where foot= moved it (the scene under it hidden)
    "footer-to-foot": ("real footer = foot > 0 ? foot_line + 1.0f + TALL_FRAME_FOOT_BAND : (real)SCREEN_HEIGHT;",
                       "real footer = (real)SCREEN_HEIGHT;", "ce"),
    # a line drawn thicker, the body starting under it with a gap
    "line-gap": ("edges[2] = band_line + 1.0f;", "edges[2] = band_line + 2.0f;", "ce"),
    # the body not shaded
    "flat-body": ("{ TALL_FRAME_BODY_TOP, TALL_FRAME_BODY_BOTTOM },", "{ TALL_FRAME_BODY_TOP, TALL_FRAME_BODY_TOP },",
                  "ce"),
    # an unset band taken as 0: no top band, the line at the top
    "band-unset": ("real band_line = (real)(band > 0 ? band : TALL_BAND);", "real band_line = (real)band;", "foot-only"),
    # a footer set at the tall layout's line taken as unset, its band to the screen's foot
    "set-as-unset": ("real footer = foot > 0 ?", "real footer = foot > 0 && foot < TALL_FOOT ?", "foot-set"),
}


def generated(control=None):
    source = read(TALL)
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    constants = "\n".join(re.findall(r"^#define TALL_(?:BAND|FOOT|FRAME_\w+) .*$", source, re.M))
    return (("under_test.inc", constants + "\n\n" + "\n\n".join(function(source, name) for name in HELPERS) + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_frame", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_frame", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
