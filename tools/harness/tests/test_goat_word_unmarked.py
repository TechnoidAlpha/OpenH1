"""A GOAT Settings choice's word without the model's best marker (port/linux/game/goat_settings.inc's
goat_word_unmarked): SMAA (BEST) shows SMAA, as the earlier Settings did; other words are kept."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["marked", "plain"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the marker never dropped
    "no-cut": ("text[length - cut] = 0;", ";", "marked"),
    # any word's end cut, marked or not
    "any-end": ("!strcmp(text + length - cut, mark)", "1", "plain"),
    # the marker alone cut to nothing
    "whole": ("length > cut", "length >= cut", "plain"),
    # cut one past the marker's start: a space left
    "off-by-one": ("text[length - cut] = 0;", "text[length - cut + 1] = 0;", "marked"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_word_unmarked")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_word_unmarked", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_word_unmarked", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
