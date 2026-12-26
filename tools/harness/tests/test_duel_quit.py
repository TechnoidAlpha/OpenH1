"""A player quits a Duel game: the real host's update (port/linux/game/duel.c) over the real rules, the engine's real
game_engine_should_end_game (source/game/game_engine.c) and Slayer's real end of the game at its score
(source/game/game_engine_slayer.c). The one left has the round's point, which can win the match; the game waits for the
next opponent and ends at its score, its time limit or with nobody in it; another mode's game ends with one player left,
as before."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["only-opponent", "winner-between-rounds", "last-point", "nobody-left", "time-limit", "other-modes"]

# a fault, the case that must catch it, and the message of the check it must fail at
NEGATIVE_CONTROLS = {
    # the game ended as the only opponent quits, as it was
    "game-ends": ((" && !duel_waits_for_opponent()", ""), "only-opponent", "the game goes on"),
    # the same as the round's winner quits between rounds
    "game-ends-between": ((" && !duel_waits_for_opponent()", ""), "winner-between-rounds", "the loser waits"),
    # a Duel game that never ends once empty
    "empty-waits": (("return duel_host() && (duel.rules.fighter[0] != NONE || duel.rules.line_count > 0);",
                     "return duel_host();"), "nobody-left", "a game nobody is in ends"),
    # every mode's game kept open
    "every-mode-waits": (("return duel_host() && (", "return ("), "other-modes", "another mode's game ends"),
    # the time limit passed over for a waiting game
    "no-time-limit": (("if (game_engine && game_variant_options_get()->time_limit > 0 &&",
                       "if (game_engine && !duel_waits_for_opponent() && game_variant_options_get()->time_limit > 0 &&"),
                      "time-limit", "the time limit ends a wait"),
    # the leave logged but the rules never told: the fight goes on against nobody
    "rules-not-told": (("\t\t\tduel_rules_leave(&duel.rules, slot);\n", ""), "only-opponent", "the one left wins"),
    # a quit's round won without its point, so it never wins the match
    "no-point": (("if (event->winner != NONE)\n\t\t\tgame_engine_slayer_adjust_score",
                  "if (event->winner != NONE && event->cause != DUEL_RULES_CAUSE_LEFT)\n"
                  "\t\t\tgame_engine_slayer_adjust_score"), "last-point", "the point that wins the match"),
    # a game that waits for players kept open past its score too
    "score-never-ends": (("slayer_get_score(index, _get_score_team) >=",
                          "!duel_waits_for_opponent() && slayer_get_score(index, _get_score_team) >="), "last-point",
                         "the match ends on a quit's point"),
    # the point given to the one who left
    "point-to-leaver": (("game_engine_slayer_adjust_score(duel_player_of_slot(event->winner), 1);",
                         "game_engine_slayer_adjust_score(duel_player_of_slot(event->loser), 1);"), "only-opponent",
                        "who is not in the game"),
}


def slayer_score_ends_game():
    """The end of Slayer's update of a player: the game ended once their score wins it."""
    update = function(read("source/game/game_engine_slayer.c"), "slayer_player_update")
    start = update.index("\tif (!network_game_distributed_client() &&\n\t\tslayer_get_score(")
    return "static void slayer_score_ends_game(long index)\n{\n" + update[start:]


def generated(fault=None):
    engine = read("source/game/game_engine.c")
    duel = read("port/linux/game/duel.c")
    rules = read("port/linux/game/duel_rules.c")
    names = re.findall(r"^(?:static )?\w[\w *]*?\b(duel_rules_\w+)\(\s*$", rules, re.M)
    names_text = duel[duel.index("static char const *const duel_cause_names[]"):]
    code = "\n".join([
        names_text[:names_text.index("};") + 2],
        *(function(duel, name) for name in ("duel_player_of_slot", "duel_waits_for_opponent", "duel_take_players",
                                            "duel_act", "duel_host_update")),
        *(function(engine, name) for name in ("players_in_game", "multiple_teams_alive", "game_engine_port_bot_left",
                                              "game_engine_should_end_game")),
        slayer_score_ends_game()])
    if fault:
        code = mutated(code, *fault)
    header = read("port/linux/game/duel_rules.h")
    return ("rules.inc", header + "\n" + "\n".join(function(rules, name) for name in names)), ("generated.inc", code)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("duel_quit", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("duel_quit", generated(fault)), case)
    assert status == CHECK_FAILED, f"duel_quit with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, f"duel_quit with a fault ({control}) failed '{case}' at another check than {message!r}: {output}"
