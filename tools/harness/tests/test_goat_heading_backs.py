"""GOAT Settings' way back by a heading (port/linux/game/goat_settings.inc's goat_heading_backs): a click on a page
section's page's crumb ("< DISPLAY") goes back, as pre-PR af62ba7bd's goat_heading_click; other headings do not, nor
the crumb's words once no section page is open."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["crumb", "others", "closed"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # no heading goes back
    "never": ("return section && heading && heading == crumb;", "return 0;", "crumb"),
    # every heading goes back
    "any-heading": ("heading == crumb", "heading", "others"),
    # the crumb goes back with no section page open
    "no-section": ("return section && ", "return ", "closed"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_heading_backs")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_heading_backs", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_heading_backs", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
