"""<header detail-do> (port/linux/game/menu_screen_tall.inc): the detail's link, a chevron before its words and,
while lit, a frame round both, about the detail's middle; no link while it has no words."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
HELPERS = ("tall_detail_words_color", "tall_detail_link_box", "tall_detail_key_left", "tall_pointer_keeps_cue")

CASES = ["link", "no-words", "chevron-clear", "key-cap", "colour", "cue"]

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # a link with no words: an empty frame to click
    "no-words-linked": ("if (words <= 0.0f)\n\t\treturn FALSE;", "if (words < 0.0f)\n\t\treturn FALSE;", "no-words"),
    # the chevron against the words
    "no-gap": ("*chevron = right - words - TALL_DETAIL_CHEVRON_GAP - TALL_DETAIL_CHEVRON_WIDTH;",
               "*chevron = right - words - TALL_DETAIL_CHEVRON_WIDTH + 1.0f;", "chevron-clear"),
    # the frame from the chevron, not a pad before it
    "no-pad": ("box[0] = *chevron - TALL_DETAIL_FRAME_PAD;", "box[0] = *chevron;", "link"),
    # the frame from the detail's top, not about its middle
    "top-aligned": ("box[1] = middle - TALL_BUTTON_FRAME_HEIGHT * 0.5f;", "box[1] = middle;", "link"),
    # the key's cap over the words: no room for itself
    "key-over-words": ("(short)(words + 0.5f) - advance", "(short)(words + 0.5f)", "key-cap"),
    # the words at rest in the column's own grey, as before
    "rest-grey": ("lit ? TALL_DETAIL_LIT : TALL_DETAIL_BLUE;", "lit ? TALL_DETAIL_LIT : 0xFFCCCCCCUL;", "colour"),
    # the blue given as 0xAARRGGBB, where the words take 0xRRGGBBAA
    "argb-as-is": ("return ((argb & 0xFFFFFFUL) << 8) | ((argb >> 24) & 0xFFUL);", "return argb;", "colour"),
    # the words staying blue while lit
    "lit-blue": ("lit ? TALL_DETAIL_LIT : TALL_DETAIL_BLUE;", "TALL_DETAIL_BLUE;", "colour"),
    # the link's own focus taking the cue to the chevron (P37: the cap gone under CHANGES)
    "link-takes-cue": ("return widget != NULL && bar != NULL && (widget == detail || widget == bar);", "return FALSE;", "cue"),
    # the link's bar taking it (the pointer's click reaches the bar's child, its passing either)
    "bar-takes-cue": ("(widget == detail || widget == bar)", "(widget == detail)", "cue"),
    # every widget the pointer focuses keeping the cue: rows too
    "all-keep": ("return widget != NULL && bar != NULL && (widget == detail || widget == bar);", "return TRUE;", "cue"),
}


def generated(control=None):
    source = read(TALL).replace("\r\n", "\n")
    if control:
        source = mutated(source, *NEGATIVE_CONTROLS[control][:2])
    constants = "\n".join(re.findall(r"^#define TALL_(?:DETAIL_\w+|BUTTON_FRAME_HEIGHT) .*$", source, re.M))
    return (("under_test.inc", constants + "\n\n" + "\n\n".join(function(source, name) for name in HELPERS) + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_detail_link", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_detail_link", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
