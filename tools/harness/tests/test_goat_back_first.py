"""Back from a page section's page in GOAT Settings (port/linux/game/goat_settings.inc's goat_back_first): the
row that opened it in the middle, as pre-PR's sub-page's jump; not at the foot."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["middle", "top", "fallback"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the row at the foot (the split's)
    "foot": ("chosen - shown / 2", "chosen - shown + 1", "middle"),
    # the row at the top
    "row-top": ("chosen - shown / 2", "chosen", "middle"),
    # no floor: a first row before the list's
    "no-floor": ("(short)MAX(0, chosen - shown / 2)", "(short)(chosen - shown / 2)", "top"),
    # not back taken as back
    "always": ("if (!back || shown <= 0)", "if (shown <= 0)", "fallback"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_back_first")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_back_first", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_back_first", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
