"""The gametype editor's OK (port/linux/game/menu_functions.c's gametype_option_shown and gametype_option_kept): a
value its spinner does not offer (Glassed's MODE, a MODE hidden with its setting off, a value a file wrote) is kept
while the player leaves the spinner where it showed it; a choice the player made, or an offered value, is written."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

CASES = ["not-offered", "chosen"]

# a fault in the rule, and the case that must catch it
NEGATIVE_CONTROLS = {
    # (the old OK: every spinner's value written, Glassed's mode lost)
    "always-written": (("return selected == gametype_option_shown(option, offered, value);", "return FALSE;"),
                       "not-offered"),
    # a value kept though the player moved its spinner
    "choice-ignored": (("return selected == gametype_option_shown(option, offered, value);", "return TRUE;"),
                       "chosen"),
    # a hidden item shown where it is (its spinner stops before it)
    "hidden-shown": (("return index >= offered ? 0 : index;", "return index;"), "not-offered"),
}


def generated(fault=None):
    source = read("port/linux/game/menu_functions.c")
    code = "\n".join([structure(source, "gametype_option"), function(source, "gametype_option_index"),
                      function(source, "gametype_option_shown"), function(source, "gametype_option_kept")])
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("gametype_editor_keep", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("gametype_editor_keep", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"gametype_editor_keep with a fault ({control}) passed '{case}': the test cannot see it"
