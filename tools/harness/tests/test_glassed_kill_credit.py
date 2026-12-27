"""A kill that no player's hit finished (the fire, the Covenant, a fall) goes to the player who did the damage, whatever
their slot (source/game/game_statistics.c): a Glassed game with its Covenant on puts each player on team 10 + slot, so
an attacker's slot is not their team there; in every other game's free for all it is."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, function, mutated, read, run, structure  # noqa: E402

CASES = ["every-slot", "marines-off", "own-damage", "ai-most", "no-player", "other-games"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # the attacker's slot taken for their team
    "slot-as-team": (("game_team_is_enemy(dead_team_index, attacker_team_index)",
                      "game_team_is_enemy(dead_team_index, (short)attacker->player_index)"), "every-slot",
                     "slot 2 hurt slot 0 most: the kill is slot -1's"),
    # a team asked for an entry of no player: the refusal's line in every match
    "none-unguarded": (("attacker->player_index == NONE ? NONE :\n", "\n"), "no-player", "a line logged of a team"),
    # every game's teams taken for Glassed's
    "mapped-everywhere": (("if (!(royale_glassed() && glassed_ai.on))\n\t\treturn slot;",
                           "if (0)\n\t\treturn slot;"), "other-games", "the kill is slot"),
}


def generated(fault=None):
    units = read("source/units/units.h")
    allegiance = read("source/game/game_allegiance.c")
    ai = read("port/linux/game/glassed_ai.c")
    ai_rules = read("port/linux/game/glassed_ai_rules.c")
    rules = "\n".join([
        *(f"#define {name} {constant(source, name)}" for source, name in (
            (units, "MAXIMUM_ATTACKERS_PER_UNIT"), (allegiance, "NUMBER_OF_GAME_TEAMS"))),
        re.sub(r'^#include [<"].*[>"].*$', "", read("port/linux/game/glassed_ai_rules.h"), flags=re.M),
        structure(units, "unit_attacker")])
    code = "\n".join([
        *(function(ai_rules, name) for name in ("glassed_ai_player_team", "glassed_ai_provoked", "glassed_ai_marines_enemy")),
        *(function(ai, name) for name in ("glassed_ai_free_for_all_team", "glassed_ai_team_is_enemy")),
        function(allegiance, "game_team_is_enemy"),
        function(read("source/game/game_statistics.c"), "game_statistics_record_kill")])
    return ("rules.inc", rules), ("generated.inc", mutated(code, *fault) if fault else code)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_kill_credit", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_kill_credit", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_kill_credit with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, \
        f"glassed_kill_credit with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
