"""GOAT Settings lists a row that only another row's value or the game's state hides (when=), dimmed with its
reason, as pre did (port/linux/game/goat_settings.inc's goat_model_shown, goat_model_row's second pass,
goat_row_dimmed): FRAME RATE LIMIT with VSync on, TOUCH CROUCH off a touchscreen. A platform's hiding it still hides
it."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["listed", "platform", "either"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # another row's value hiding it, as the code before the change
    "value-hides": ("if (!memchr(condition, '=', term) && ", "if (", "listed"),
    # the game's state hiding it
    "state-hides": ("!goat_state_reason(condition + not, term - not, FALSE) &&", "", "listed"),
    # "!" ignored: a platform term's other side taken as its own
    "not-ignored": ("settings_condition_term(NULL, condition + not, term - not) == not)",
                    "settings_condition_term(NULL, condition + not, term - not) == FALSE)", "platform"),
    # the first alternative alone read
    "first-only": ("\t\tif (all)\n\t\t\treturn TRUE;", "\t\treturn all;", "either"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_model_shown")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_model_shown", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_model_shown", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


# the page's row: its second pass the rule's, and such a row is dimmed (else it is listed lit, or not at all)
SECOND_PASS = "(pass ? goat_model_shown(row->when) && !goat_place_taken(screen, index) :"
WHEN_DIMS = "(listed->row->when && !goat_model_condition(listed->page, listed->row->when))"


def test_rows_listed_dimmed():
    source = read(SOURCE)
    assert SECOND_PASS in function(source, "goat_model_row"), "a row its when= hides is never listed"
    assert WHEN_DIMS in function(source, "goat_row_dimmed"), "a row its when= hides is listed lit"
    assert "listed->row->enabled : listed->row->when;" in function(source, "goat_dimmed_reason"), \
        "a row its when= hides gives no reason"


@pytest.mark.parametrize("line", [SECOND_PASS, WHEN_DIMS])
def test_negative_control_rows(line):
    faulty = read(SOURCE).replace(line, "FALSE")
    assert faulty != read(SOURCE), "the line moved: the control no longer removes it"
    assert line not in faulty, "the code without it passed: the test cannot see it"
