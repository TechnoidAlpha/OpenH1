"""GOAT Settings' help (port/linux/game/goat_settings.inc's goat_help_lit): *words* become the mark that lights them
white (U+E000), as the pre-PR Settings' help lit its default and the player's value; other stars stay."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["marked", "stars"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # no marks made: the stars dropped and nothing lit
    "no-mark": ("lit[at++] = '\\xEE'; lit[at++] = '\\x80'; lit[at++] = '\\x80';\n\t\t\tfor", "for", "marked"),
    # a star with a space after it lit
    "space-after": ("value[index + 1] != ' ' && ", "", "stars"),
    # a pair closed after a space lit
    "space-before": (" && next[-1] != ' '", "", "stars"),
    # two stars with nothing between lit
    "empty-pair": (" && value[index + 1] != '*'", "", "stars"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_help_lit")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_help_lit", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_help_lit", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
