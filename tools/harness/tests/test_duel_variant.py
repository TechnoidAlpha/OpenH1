"""A Duel game's variant (port/linux/game/duel.c's duel_initialize_for_new_map): no lives, and no odd man out, which
would count a player with no unit out of the game."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["lives", "odd-man-out"]

# a fault, the case that must catch it, and the message of the check it must fail at
NEGATIVE_CONTROLS = {
    "lives-kept": (("\tvariant->universal_variant.lives = 0;\n", ""), "lives", "keeps 2 lives"),
    "odd-man-out-kept": (("\tvariant->universal_variant.odd_man_out = FALSE;\n", ""), "odd-man-out",
                         "keeps odd man out"),
}


def generated(fault=None):
    duel = read("port/linux/game/duel.c")
    constants = "\n".join(re.findall(r"^#define DUEL_(?:\w+_SECONDS) \d+$", duel, re.M) +
                          re.findall(r"^#define DUEL_RULES_MAXIMUM_SLOTS \d+$", read("port/linux/game/duel_rules.h"),
                                     re.M))
    code = function(duel, "duel_initialize_for_new_map")
    if fault:
        code = mutated(code, *fault)
    return ("constants.inc", constants), ("generated.inc", code)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("duel_variant", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("duel_variant", generated(fault)), case)
    assert status == CHECK_FAILED, f"duel_variant with a fault ({control}) passed '{case}': {output}"
    assert message in output, f"duel_variant with a fault ({control}) failed '{case}' at another check: {output}"
