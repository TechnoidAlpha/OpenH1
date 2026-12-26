"""The gametype editor's OK (port/linux/game/menu_functions.c's gametype_option_shown and gametype_option_kept): a
MODE its spinner does not offer (Glassed's, one hidden with its setting off) is kept while the player leaves the spinner
where it showed it; a choice the player made, an offered value, and what any other row shows are written."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

CASES = ["not-offered", "chosen", "other-rows"]

# a fault in the rule, and the case that must catch it
NEGATIVE_CONTROLS = {
    # (the old OK: every spinner's value written, Glassed's mode lost)
    "always-written": (("return selected == gametype_option_shown(option, offered, value);", "return FALSE;"),
                       "not-offered"),
    # a value kept though the player moved its spinner
    "choice-ignored": (("return selected == gametype_option_shown(option, offered, value);", "return TRUE;"),
                       "chosen"),
    # every row's value kept: a gametype's score to win not the one its row shows
    "every-row-kept": (('if (strncmp(option->spinner, "oce_mode_spinner", WIDGET_NAME_LENGTH))\n\t\treturn FALSE;', ""),
                       "other-rows"),
    # a hidden item shown where it is (its spinner stops before it)
    "hidden-shown": (("return index >= offered ? 0 : index;", "return index;"), "not-offered"),
}


def generated(fault=None):
    source = read("port/linux/game/menu_functions.c")
    code = "\n".join([re.search(r"^#define WIDGET_NAME_LENGTH .*$", source, re.M).group(0), structure(source, "gametype_option"), function(source, "gametype_option_index"),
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
