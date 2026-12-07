"""GOAT Settings' KEEP or REVERT (port/assets/menus/screens/goat_keep.xml, port/linux/game/goat_keep_revert.inc), as
pre-PR af62ba7bd's: drawn as the stock alerts are, its bar the countdown left, and REVERT's band saying DISPLAY
CHANGE REVERTED."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import mutated, read  # noqa: E402

SOURCES = {
    "alert": "port/assets/menus/screens/goat_keep.xml",
    "bar": "port/assets/menus/screens/goat_keep.xml",
    "notice": "port/linux/game/goat_keep_revert.inc",
}
CASES = list(SOURCES)

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the plain dialog look
    "plain": (' style="alert"', "", "alert"),
    # no countdown bar
    "no-bar": (' bar="goat.keep_left"', "", "bar"),
    # REVERT says nothing
    "silent-revert": ('    goat_notice_set("DISPLAY CHANGE REVERTED");\n'.replace("    ", "\t"), "", "notice"),
}


def holds(case, source):
    if case in ("alert", "bar"):
        dialog = re.search(r"<dialog [^>]*>", source).group(0)
        return ('style="alert"' if case == "alert" else 'bar="goat.keep_left"') in dialog
    # REVERT's answer, after the display is applied again
    answer = source[source.index("static void goat_keep_answer("):]
    answer = answer[answer.index("settings_held_revert();"):answer.index("\n}")]
    return 'goat_notice_set("DISPLAY CHANGE REVERTED");' in answer


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    assert holds(case, read(SOURCES[case])), case


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    old, new, case = NEGATIVE_CONTROLS[control]
    source = read(SOURCES[case]).replace("\r\n", "\n")
    assert not holds(case, mutated(source, old, new)), \
        f"the code with a fault ({control}) passed '{case}': the test cannot see it"
