"""A downed player's controls (port/linux/game/royale.c's royale_downed_controls): no shots, jumps, equipment or action,
but the action let through in a vehicle's seat, the way out of it."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run  # noqa: E402

CASES = ["on_foot", "seated"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    "no-way-out": (("(seated ? 0 : FLAG(_unit_control_action_bit))", "FLAG(_unit_control_action_bit)"), "seated",
                   "no way out of the seat"),
    "action-on-foot": (("(seated ? 0 : FLAG(_unit_control_action_bit))", "0"), "on_foot", "let through"),
    "seated-fires": (("flags & ~(UNIT_CONTROL_GUNNER_MASK |", "flags & ~((seated ? 0 : UNIT_CONTROL_GUNNER_MASK) |"),
                     "seated", "let through"),
}


def generated(fault=None):
    units = read("source/units/units.h")
    code = "\n\n".join([enum_with(units, "_unit_control_action_bit"),
                        function(read("port/linux/game/royale.c"), "royale_downed_controls")])
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_downed", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_downed", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_downed with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_downed with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
