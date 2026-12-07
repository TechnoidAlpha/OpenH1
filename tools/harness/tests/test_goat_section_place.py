"""GOAT Settings' sections (port/linux/game/goat_settings.inc's goat_section_place): a section inside the page
section before it (inside="true") lists nothing on the tab and is a heading on that page, as pre-PR Settings'
ADVANCED GRAPHICS sub-page's DETAIL, LIGHTING and MOTION."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["tab", "page", "plain"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # inside ignored: the sections of a page listed on the tab
    "inside-ignored": ("if (inside && *paged)", "if (0)", "tab"),
    # inside without a page section before it taken in
    "no-page-check": ("if (inside && *paged)", "if (inside)", "plain"),
    # every page's inner sections headings on any page open
    "any-page": ("return open && open == *region ?", "return open ?", "page"),
    # a new section's rows left under the first
    "region-kept": ("*region = at;", "*region = *region ? *region : at;", "tab"),
}


def generated(fault=None):
    source = read(SOURCE)
    code = function(source, "goat_section_kind") + "\n" + function(source, "goat_section_place")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_section_place", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_section_place", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
