"""A <table badge="capsule">'s badges (menu_screen_tall.inc's tall_badge_width, tall_badge_box and tall_badge_draw:
a capsule as wide as the badge's words and a pad each side, the stock pill's width at least, drawn under the badge's
words in the controls' blue; a stock table's badges keep their pill picture and width)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
CASES = ["badge-width", "badge-box", "badge-draw"]
CONSTANTS = ("TALL_BADGE_WIDTH", "TALL_BADGE_PAD", "TALL_BADGE_HEIGHT", "TALL_CONTROL_BLUE",
             "TALL_CONTROL_FILL_FOCUSED")

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # a capsule narrower than the stock pill for short words
    "no-least": ("MAX(TALL_BADGE_WIDTH, words + 2 * TALL_BADGE_PAD)", "words + 2 * TALL_BADGE_PAD", "badge-width"),
    # a pad on one side only
    "one-pad": ("words + 2 * TALL_BADGE_PAD", "words + TALL_BADGE_PAD", "badge-width"),
    # a stock table's pill sized to its words too
    "stock-sized": ("if (badge != MENU_SCREEN_BADGE_CAPSULE)\n\t\treturn TALL_BADGE_WIDTH;\n", "", "badge-width"),
    # a capsule shorter than the pill
    "short-capsule": ("top + (real)TALL_BADGE_HEIGHT", "top + (real)TALL_BADGE_HEIGHT - 2.0f", "badge-box"),
    # a capsule drawn over a stock table's pill picture
    "stock-drawn": ("tall->table->badge != MENU_SCREEN_BADGE_CAPSULE || ", "", "badge-draw"),
    # a hidden row's badge drawn
    "hidden-row": ("if (!row->row || !row->row->visible)", "if (!row->row)", "badge-draw"),
}


def generated(control=None):
    tall = read(TALL).replace("\r\n", "\n")
    defines = []
    for name in CONSTANTS:
        match = re.search(r"^#define " + name + r" .*$", tall, re.M)
        assert match, name
        defines.append(match.group(0))
    code = "\n".join(defines) + "\n\n" + "\n\n".join(
        function(tall, name) for name in ("tall_badge_width", "tall_badge_box", "tall_badge_draw"))
    if control:
        code = mutated(code, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_badge_capsule", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    status, output = run(build("menu_badge_capsule", generated(control)), NEGATIVE_CONTROLS[control][2])
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed: the test cannot see it"
