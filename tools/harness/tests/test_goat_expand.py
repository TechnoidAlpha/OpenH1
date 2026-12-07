"""GOAT Settings' long groups (port/linux/game/goat_settings.inc's goat_expand_shown, goat_expand_words): more than
12 rows show 8 and SHOW ALL (N), or all and SHOW FEWER while open; 12 or fewer show all."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
FUNCTIONS = ("goat_expand_shown", "goat_expand_words")
CASES = ["short", "long", "words"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a group of exactly 12 cut short
    "most-off-by-one": ("rows <= GOAT_EXPAND_MOST", "rows < GOAT_EXPAND_MOST", "short"),
    # an open group still cut short
    "open-ignored": ("rows <= GOAT_EXPAND_MOST || open ?", "rows <= GOAT_EXPAND_MOST ?", "long"),
    # SHOW ALL's count left out
    "no-count": ('snprintf(text, size, "SHOW ALL (%d)", (int)rows);', 'snprintf(text, size, "SHOW ALL");', "words"),
    # the open group's row still SHOW ALL
    "never-fewer": ("if (open)", "if (0)", "words"),
}


def generated(fault=None):
    code = "\n".join(function(read(SOURCE), name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_expand", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_expand", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
