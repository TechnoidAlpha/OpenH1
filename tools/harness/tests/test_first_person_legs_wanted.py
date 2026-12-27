"""Whose legs are drawn in first person (port/linux/game/first_person_legs.c's first_person_legs_wanted): a local
player's own unit's, alive and seen, with their setting on; never a unit of no local player, as a squad-mate's
watched, whose body would be drawn about the camera."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, player_settings_slots, read, run  # noqa: E402

CASES = ["own", "mate", "off", "dead", "hidden"]


def generated(fault=None):
    code = read("port/linux/game/first_person_legs.c")
    text = "\n".join(function(code, name) for name in
                     ["first_person_legs_local_player", "first_person_legs_enabled", "first_person_legs_wanted"])
    if fault:
        text = mutated(text, *fault)
    return ("slots.inc", player_settings_slots()), ("under_test.inc", text)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("first_person_legs_wanted", generated()), case)
    assert status == 0, output


def test_negative_control():
    # whose unit it is not looked at: no player's setting is the default, on
    fault = ("first_person_legs_local_player(object_index) == NONE || ", "")
    status, output = run(build("first_person_legs_wanted", generated(fault)), "mate")
    assert status == CHECK_FAILED, output
    assert "a watched mate's body" in output, output
