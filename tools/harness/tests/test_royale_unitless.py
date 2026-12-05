"""Royale's no-unit rule (port/linux/game/royale.c): a slot in the fight with no unit goes out, but not while a spawn
asked for is coming (royale_spawn_wait_holds). In a Glassed game that hold lasts ROYALE_SPAWN_WAIT_SECONDS at most,
so a slot brought back whose unit never comes goes out and the round can end; in Royale it lasts as it did."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, function, mutated, read, run  # noqa: E402

CASES = ["bound", "royale"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # the bound removed: a spawn asked for holds the rule off for good, and the slot never goes out
    "bound-removed": (("return ++*waited < ROYALE_SPAWN_WAIT_SECONDS * TICKS_PER_SECOND;", "return TRUE;"), "bound",
                      "the slot never goes out"),
    # the bound in Royale too: Royale's rule changed
    "bound-in-royale": (("\tif (!bounded)\n\t\treturn TRUE;\n", ""), "royale", "Royale's hold ended"),
    # the wait never cleared: a second spawn asked for goes out early
    "wait-kept": (("\t\t*waited = 0;\n\t\treturn FALSE;", "\t\treturn FALSE;"), "bound", "the wait kept"),
}


def generated(fault=None):
    royale = read("port/linux/game/royale.c")
    code = f"#define ROYALE_SPAWN_WAIT_SECONDS {constant(royale, 'ROYALE_SPAWN_WAIT_SECONDS')}\n" + \
        function(royale, "royale_spawn_wait_holds")
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_unitless", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_unitless", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_unitless with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_unitless with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
