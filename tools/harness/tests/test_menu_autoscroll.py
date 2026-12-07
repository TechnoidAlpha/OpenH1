"""A table of scroll="pixel"'s middle-button autoscroll (port/linux/game/menu_screen_tall.inc's tall_auto_speed), as
pre-PR af62ba7bd's: no run within TALL_AUTO_DEAD of its anchor, then faster further from it, toward the pointer's side,
up to TALL_AUTO_MOST."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_screen_tall.inc"
CONSTANTS = ["TALL_AUTO_DEAD", "TALL_AUTO_RATE", "TALL_AUTO_MOST"]
CASES = ["dead", "sides", "most"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # no dead zone: the anchor's own place runs
    "no-dead": ("from > TALL_AUTO_DEAD ? from - TALL_AUTO_DEAD", "from > 0 ? from", "dead"),
    # always down
    "one-way": ("from + TALL_AUTO_DEAD : 0", "-(from + TALL_AUTO_DEAD) : 0", "sides"),
    # no limit
    "unlimited": ("return PIN(past * TALL_AUTO_RATE, -TALL_AUTO_MOST, TALL_AUTO_MOST);",
                  "return past * TALL_AUTO_RATE;", "most"),
}


def generated(fault=None):
    source = read(SOURCE)
    defines = [re.search(r"(?m)^#define " + name + r" \S+", source).group(0) for name in CONSTANTS]
    code = "\n".join(defines) + "\n\n" + function(source, "tall_auto_speed")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_autoscroll", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_autoscroll", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
