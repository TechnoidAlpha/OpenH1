"""GOAT Settings' choice rows at their ends (port/linux/game/goat_settings.inc's goat_choice_wraps and
goat_choice_limit): every choice wraps past either end, a choice drawn as a bar stops, its arrow at that end dimmed."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
FUNCTIONS = ("goat_choice_wraps", "goat_choice_limit")
CASES = ["wraps", "limits", "unknown"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a toggle alone wrapping, every other choice stopping at its ends (the chain's rule)
    "toggle-only": ("return count > 1 && !bar;", "return count == 2;", "wraps"),
    # no choice wrapping, stepping stopping at the ends
    "none-wrap": ("return count > 1 && !bar;", "return 0;", "wraps"),
    # a bar wrapping as a choice does
    "bar-wraps": ("return count > 1 && !bar;", "return count > 1;", "wraps"),
    # the right end never reached (the last value's arrow lit)
    "no-right-end": ("index == count - 1 ? 1 : 0", "0", "limits"),
    # the ends swapped
    "ends-swapped": ("index == 0 ? -1 : index == count - 1 ? 1 : 0", "index == 0 ? 1 : index == count - 1 ? -1 : 0",
                     "limits"),
    # a value not among the choices taken as the first
    "unknown-first": ("if (index < 0 || index >= count)\n\t\treturn 0;\n", "", "unknown"),
}


def generated(fault=None):
    code = "\n\n".join(function(read(SOURCE), name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_choice_ends", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_choice_ends", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
