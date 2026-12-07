"""A page section's page in GOAT Settings (port/linux/game/goat_settings.inc's goat_section_crumb and
goat_section_heading): its first heading "< DISPLAY" (U+2039, the tab's name), the way back as pre-PR's sub-page; its
rows under their own page's sections (HDR), each heading once."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["crumb", "headings"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # no arrow: the tab's name alone
    "no-arrow": ('"\\xE2\\x80\\xB9 %s"', '"%s"', "crumb"),
    # a tab with no name: an arrow alone
    "no-fallback": ('tab && tab[0] ? tab : "BACK"', 'tab ? tab : ""', "crumb"),
    # every row headed, its section the same as the last
    "repeat": (" || (last && !strcmp(last, own))", "", "headings"),
    # a row under no section headed (NULL)
    "no-own": ("!own || !own[0] || ", "!own || ", "headings"),
}


def generated(fault=None):
    source = read(SOURCE)
    code = function(source, "goat_section_crumb") + "\n" + function(source, "goat_section_heading")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_section_crumb", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_section_crumb", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
