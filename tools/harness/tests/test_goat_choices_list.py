"""GOAT Settings' choices' pop-up (port/linux/game/goat_settings.inc's goat_choices_dropdown, goat_choices_lists and
goat_choices_first): a choice of 5 values or more not drawn as a bar (2 or more for a dropdown's row) opens its values
in a pop-up, the value chosen in the middle of its rows as it opens, no row past either end."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
FUNCTIONS = ("goat_choices_dropdown", "goat_choices_lists", "goat_choices_first")
DEFINES = "#define GOAT_LIST_LEAST 5\n\n"
DROPDOWNS = "static char const goat_choices_dropdowns[]"
CASES = ["lists", "dropdown", "first"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a bar opens the pop-up too
    "bar-listed": ("GOAT_LIST_LEAST) && !bar", "GOAT_LIST_LEAST)", "lists"),
    # one value fewer opens it
    "least-short": ("(dropdown ? 2 : GOAT_LIST_LEAST)", "(dropdown ? 2 : GOAT_LIST_LEAST - 1)", "lists"),
    # a dropdown's single value opens it
    "dropdown-single": ("(dropdown ? 2 : GOAT_LIST_LEAST)", "(dropdown ? 1 : GOAT_LIST_LEAST)", "lists"),
    # a dropdown's row needs 5 values too
    "dropdown-ignored": ("(dropdown ? 2 : GOAT_LIST_LEAST)", "GOAT_LIST_LEAST", "lists"),
    # a key's start matches a longer key
    "prefix-match": ("if (size == length && !strncmp(word, key, length))", "if (!strncmp(word, key, length))",
                     "dropdown"),
    # the value chosen at the top, not the middle
    "not-middle": ("(short)(chosen - shown / 2)", "chosen", "first"),
    # rows past the last value
    "past-end": ("if (first > count - shown)", "if (0)", "first"),
    # a row before the first value
    "before-start": ("return (short)(first < 0 ? 0 : first);", "return first;", "first"),
}


def generated(fault=None):
    source = read(SOURCE).replace("\r\n", "\n")
    start = source.index(DROPDOWNS)
    code = source[start:source.index(";", start) + 1] + "\n\n"
    code += "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", DEFINES + code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_choices_list", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_choices_list", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def test_defines_match_the_source():
    source = read(SOURCE)
    for line in DEFINES.strip().splitlines():
        assert line in source, f"{line!r} is not the source's"
