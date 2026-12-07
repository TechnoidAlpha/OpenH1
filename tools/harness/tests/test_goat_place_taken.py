"""GOAT Settings lists one row of a same-place chain (port/linux/game/goat_settings.inc's goat_place_taken, in
goat_model_row's second pass): RENDER RESOLUTION once, not with its MetalFX and DLSS variants dimmed beside it."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["shown", "first", "alone"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a chain's row shown not seen: its variants listed beside it
    "shown-ignored": ("if (other != index && (goat_model_condition(screen, rows[other].when) ||",
                      "if (other != index && (0 ||", "shown"),
    # every loose row of a chain listed
    "every-loose": ("(other < index && goat_model_shown(rows[other].when))", "0", "first"),
    # the chain read backward only: a variant after the row shown missed
    "forward-missed": ("while (last + 1 < screen->row_count && rows[last + 1].same_place)", "while (0)", "shown"),
    # the chain run past its rows into the next
    "chain-overrun": ("while (first > 0 && rows[first].same_place)", "while (first > 0)", "alone"),
}


def generated(fault=None):
    code = function(read(SOURCE), "goat_place_taken")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_place_taken", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_place_taken", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


# the second pass asks the chain (else every variant is listed, dimmed)
USES = "goat_model_shown(row->when) && !goat_place_taken(screen, index)"


def test_second_pass_asks_chain():
    assert USES in function(read(SOURCE), "goat_model_row"), "a chain's variants are all listed"


def test_negative_control_second_pass():
    faulty = read(SOURCE).replace(USES, "goat_model_shown(row->when)")
    assert faulty != read(SOURCE), "the line moved: the control no longer removes it"
    assert USES not in function(faulty, "goat_model_row"), "the pass without the chain passed: the test cannot see it"
