"""<buttons style="frame"> (port/linux/game/menu_screen_tall.inc): each button's slot 128 wide or as wide as its words
need, the bar 2 from the screen's edges, and each frame a unit in from its slot's sides and 20 tall in the middle of
its height."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
HELPERS = ("tall_button_frame_width", "tall_bar_margin", "tall_button_frame_box")

CASES = ["slot", "margin", "box", "box-wide"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # the words' room without the pad: long words touching the frame's ends
    "no-pad": ("words + 2 * TALL_BUTTON_FRAME_PAD + 2", "words + 2", "slot"),
    # every slot as wide as its words, short ones narrower than CE's 128
    "no-slot": ("MAX(TALL_BUTTON_FRAME_SLOT, words + 2 * TALL_BUTTON_FRAME_PAD + 2)",
                "(words + 2 * TALL_BUTTON_FRAME_PAD + 2)", "slot"),
    # the frame's margin taken where the stock bar's is wanted
    "margin-always": ("return framed ? TALL_BUTTON_FRAME_MARGIN : TALL_PROMPT_MARGIN;",
                      "return TALL_BUTTON_FRAME_MARGIN;", "margin"),
    # the frame at the slot's top, not its middle
    "top-aligned": ("box[1] = y + ((real)TALL_PROMPT_HEIGHT - TALL_BUTTON_FRAME_HEIGHT) * 0.5f;", "box[1] = y;", "box"),
    # the frame's right side not in from the slot's, two frames touching
    "right-flush": ("box[2] = x + width - TALL_BUTTON_FRAME_SIDE;", "box[2] = x + width;", "box-wide"),
}


def generated(control=None):
    source = read(TALL)
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    constants = "\n".join(re.findall(r"^#define TALL_(?:PROMPT_\w+|BUTTON_FRAME_\w+) .*$", source, re.M))
    return (("under_test.inc", constants + "\n\n" + "\n\n".join(function(source, name) for name in HELPERS) + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_button_frame", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_button_frame", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
