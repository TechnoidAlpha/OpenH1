"""A page section's row's help in GOAT Settings (port/linux/game/goat_settings.inc's goat_section_help): its
section's own, else "Opens HDR CALIBRATION." as pre-PR's submenu link."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["opens", "own"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # no "Opens": an empty panel (the split's)
    "empty": ('snprintf(value, size, "Opens %s.", title);', "value[0] = 0;", "opens"),
    # an empty help taken as its own
    "empty-own": ("help && help[0]", "help", "opens"),
    # its own help ignored
    "own-ignored": ('snprintf(value, size, "%s", help);', 'snprintf(value, size, "Opens %s.", title);', "own"),
    # neither: the value left as it was
    "unset": ("value[0] = 0;", ";", "own"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_section_help")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_section_help", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_section_help", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
