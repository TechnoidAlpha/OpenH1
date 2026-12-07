"""GOAT Settings' changes that apply at restart (port/linux/game/goat_settings.inc's goat_pending_words and
goat_restart_notice), as pre-PR af62ba7bd's: the band counts the changes waiting and those of them that apply at
restart, and APPLY that saved one says so, RESTART TO APPLY where the game may start again now, else at next start.
screens/goat_settings.xml offers RESTART NOW (RT) while one is saved."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
SCREEN = "port/assets/menus/screens/goat_settings.xml"
CASES = ["count", "restart", "notice"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # one change counted as many
    "plural-one": ('count == 1 ? "" : "S"', '"S"', "count"),
    # the restart changes not counted
    "no-restart": ("if (restart > 0)", "if (restart > 99)", "restart"),
    # the notice never says to restart now
    "always-next": ('allowed ? "SAVED: RESTART TO APPLY" : ', "", "notice"),
}


def generated(fault=None):
    source = read(SOURCE)
    code = "\n\n".join(function(source, name) for name in ("goat_pending_words", "goat_restart_notice"))
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_restart", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_restart", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"


def test_restart_button():
    screen = read(SCREEN)
    assert 'key="rt" label="RESTART NOW"' in screen and 'if="goat.can_restart" do="goat restart"' in screen
