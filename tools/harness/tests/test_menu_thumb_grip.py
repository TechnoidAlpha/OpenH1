"""A table of scroll="pixel"'s thumb (menu_screen_tall.inc's tall_thumb_on: the thumb, the gap left of it and its grip
right of it, along its track; tall_thumb_grow: wider over TALL_THUMB_GROW_MS while the pointer is on it or it is
held, and back)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

TALL = "port/linux/game/menu_screen_tall.inc"
CASES = ["thumb-on", "thumb-grow"]
CONSTANTS = ("TALL_THUMB_GAP", "TALL_THUMB_WIDTH", "TALL_THUMB_GRIP", "TALL_THUMB_WIDE", "TALL_THUMB_GROW_MS")

# a fault in the code and the case that must catch it
NEGATIVE_CONTROLS = {
    # the press zone as it was (the old gap, no grip)
    "no-grip": ("x + TALL_THUMB_WIDTH + TALL_THUMB_GRIP", "x + TALL_THUMB_WIDTH + TALL_THUMB_GAP", "thumb-on"),
    # the gap left of the thumb lost
    "no-gap": ("pointer_x >= x - TALL_THUMB_GAP", "pointer_x >= x", "thumb-on"),
    # off its track still on it
    "off-track": (" &&\n\t\talong >= 0.0f && along < track", "", "thumb-on"),
    # grown at once, not over time
    "at-once": ("(real)elapsed / TALL_THUMB_GROW_MS", "1.0f", "thumb-grow"),
    # never shrunk back
    "no-shrink": ("MAX(want, wide - step)", "wide", "thumb-grow"),
    # grown past its widest
    "overgrown": ("MIN(want, wide + step)", "wide + step", "thumb-grow"),
}


def generated(control=None):
    tall = read(TALL).replace("\r\n", "\n")
    defines = []
    for name in CONSTANTS:
        match = re.search(r"^#define " + name + r" .*$", tall, re.M)
        assert match, name
        defines.append(match.group(0))
    code = "\n".join(defines) + "\n\n" + "\n\n".join(
        function(tall, name) for name in ("tall_thumb_on", "tall_thumb_grow"))
    if control:
        code = mutated(code, *NEGATIVE_CONTROLS[control][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_thumb_grip", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    status, output = run(build("menu_thumb_grip", generated(control)), NEGATIVE_CONTROLS[control][2])
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed: the test cannot see it"
