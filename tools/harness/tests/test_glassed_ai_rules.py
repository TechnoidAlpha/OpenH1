"""The real glassed_ai_* readers (port/linux/game/glassed_ai_rules.c): the AI test's two settings, strict. none opens
the gate and places nothing; an encounter's name is 1 to 31 letters, digits and _, its delay whole seconds 0 to 120
(5 if left out); the kill is whole seconds 1 to 300; a trailing colon, a unit, a sign, a space, an empty or overlong
name and a value out of range are refused, with nothing filled. While the test is on a player's team is 10 + slot,
for slots 0 to 117 alone."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["names", "strict", "bounds", "none", "kill", "kill_bounds", "teams", "team_slots"]

# the interface the cases call, and the helpers it calls
FUNCTIONS = ["glassed_ai_test_parse", "glassed_ai_kill_parse", "glassed_ai_player_team"]
HELPERS = ["glassed_ai_rules_name_character", "glassed_ai_rules_seconds"]

# a fault in each rule, the case that must catch it, and the message of the check it must fail at
NEGATIVE_CONTROLS = {
    # a trailing colon read as a delay of 0
    "trailing-colon-zero": (("\t\tif (!glassed_ai_rules_seconds(value + length + 1, GLASSED_AI_TEST_MAXIMUM_DELAY, "
                             "&test.delay_seconds))\n\t\t\treturn FALSE;",
                             "\t\tif (!value[length + 1])\n\t\t\ttest.delay_seconds = 0;\n"
                             "\t\telse if (!glassed_ai_rules_seconds(value + length + 1, GLASSED_AI_TEST_MAXIMUM_DELAY, "
                             "&test.delay_seconds))\n\t\t\treturn FALSE;"), "strict", "a trailing colon refused"),
    # the delay's upper bound removed
    "delay-unbounded": (("GLASSED_AI_TEST_MAXIMUM_DELAY, &test.delay_seconds", "2147483647L, &test.delay_seconds"),
                        "bounds", "121 refused"),
    # none read as an encounter called "none"
    "none-a-name": (("if (value[0] == 'n' && value[1] == 'o' && value[2] == 'n' && value[3] == 'e' && !value[4])",
                     "if (FALSE)"), "none", "none places nothing"),
    # the kill's upper bound of 300 removed
    "kill-unbounded": (("GLASSED_AI_KILL_MAXIMUM, &kill", "2147483647L, &kill"), "kill_bounds", "301 refused"),
    # a free-for-all's own team, the slot, kept: slot 3 the Covenant's ally
    "team-is-slot": (("return GLASSED_AI_PLAYER_TEAM_FIRST + slot;", "return slot;"), "teams",
                     "slot 0 on team 10"),
    # the slots past 117 let through, so a team passes 127
    "slots-unbounded": (("slot >= GLASSED_AI_TEAM_SLOTS", "slot >= 128"), "team_slots", "slot 118 refused"),
}


def generated(fault=None):
    header = read("port/linux/game/glassed_ai_rules.h")
    source = read("port/linux/game/glassed_ai_rules.c")
    code = "\n".join(function(source, name) for name in HELPERS + FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", header + "\n" + code),)


def test_every_function_called_by_a_case():
    """each function of the interface is called by the cases (tests/glassed_ai_rules.c), not only compiled"""
    cases = read("tools/harness/tests/glassed_ai_rules.c")
    missing = [name for name in FUNCTIONS if not re.search(r"\b" + name + r"\(", cases)]
    assert not missing, f"not called by any case: {missing}"


def test_every_function_taken():
    """every function glassed_ai_rules.c defines is taken, so a new rule cannot go untested"""
    source = read("port/linux/game/glassed_ai_rules.c")
    defined = set(re.findall(r"^(?:static )?\w[\w *]*?\b(glassed_ai_\w+)\(\s*$", source, re.M))
    assert defined == set(FUNCTIONS + HELPERS), f"defined but not taken, or taken but gone: {defined ^ set(FUNCTIONS + HELPERS)}"


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_ai_rules", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    """each fault fails its case at the check its control names, not at another the fault happens to break first"""
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_ai_rules", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_ai_rules with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"glassed_ai_rules with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"
