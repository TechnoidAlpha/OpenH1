"""GOAT Settings' VR tab (port/linux/game/goat_settings.inc's goat_tab_shown, #1731 C1): shown only while the game
plays in the headset (halo_menus_platform's "vr"), every other tab always; the tab's id "vr"."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["headset", "flat"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the tab shown out of the headset too
    "always": ('halo_menus_platform("vr", 2) > 0', "1", "flat"),
    # the platform's "not a platform" (-1) taken as shown
    "any-answer": ('halo_menus_platform("vr", 2) > 0', 'halo_menus_platform("vr", 2) != 0', "flat"),
    # another tab hidden in its place (HELP's)
    "wrong-tab": ("#define GOAT_TAB_VR (GOAT_TAB_COUNT - 2)", "#define GOAT_TAB_VR (GOAT_TAB_COUNT - 1)", "flat"),
}


def generated(fault=None):
    source = read(SOURCE)
    code = "".join((
        re.search(r"^#define GOAT_TAB_COUNT .*\n", source, re.M).group(0),
        re.search(r"^static char const \*const goat_tab_ids\[GOAT_TAB_COUNT\] =\s*\{.*?\};\n", source,
                  re.M | re.S).group(0),
        re.search(r"^#define GOAT_TAB_VR .*\n", source, re.M).group(0),
        function(source, "goat_tab_shown"), "\n"))
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code.replace("\r\n", "\n")),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_vr_tab", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_vr_tab", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
