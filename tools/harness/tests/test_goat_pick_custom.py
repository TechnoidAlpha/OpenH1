"""GOAT Settings' choice bar (port/linux/game/goat_settings.inc's goat_pick and goat_choices_takes), as pre-PR
af62ba7bd's: a click or a tap along Quality's bar never lands on CUSTOM, which is not a value of its own, as a step
along the row passes it over."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["pick-asks", "custom-refused"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    "pick-takes-any": ("if (at == index || !goat_choices_takes(setting, at))", "if (at == index)", "pick-asks"),
    "custom-taken": ('!strcmp(setting->values[index], "custom")', '!strcmp(setting->values[index], "kustom")',
                     "custom-refused"),
}


def holds(case, source):
    if case == "pick-asks":
        pick = function(source, "goat_pick")
        bar = pick[:pick.index("goat_choice_take(setting, at);")]
        return re.search(r"if \(at == index \|\| !goat_choices_takes\(setting, at\)\)\s*return FALSE;", bar) is not None
    takes = function(source, "goat_choices_takes")
    return ('!(!strcmp(setting->setting, "display.graphics") && !strcmp(setting->values[index], "custom"))'
            in takes)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    assert holds(case, read(SOURCE).replace("\r\n", "\n")), case


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    old, new, case = NEGATIVE_CONTROLS[control]
    source = read(SOURCE).replace("\r\n", "\n")
    assert not holds(case, mutated(source, old, new)), \
        f"the code with a fault ({control}) passed '{case}': the test cannot see it"
