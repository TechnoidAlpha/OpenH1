"""One who joins a Royale or Glassed round in progress watches it: royale.c's royale_player_watching, the statement in
director.c that gives a player with no unit the dead camera (which dead_spectate.c turns to someone in the fight), and
royale_cinema.c's cinema_camera_mode, whose view over the island they have while there is no one to watch."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run  # noqa: E402

CASES = ["late-joiner", "leavers-slot", "never-had-a-unit", "in-the-fight", "lobby", "other-games", "drop-overview"]

# a fault, the code it is in, and the case that must catch it
NEGATIVE_CONTROLS = {
    # (the dead camera asks for a death: as it was)
    "no-royale-case": (("royale_player_watching(player_index)", "FALSE"), "director", "late-joiner"),
    # (one put out before their unit came, their squadmate alive)
    "watcher-forgotten": (("state == ROYALE_PLAYER_SPECTATING || ", ""), "watching", "never-had-a-unit"),
    # (watching in a game that is not Royale's, and in the lobby)
    "any-phase": (("royale_phase() >= ROYALE_PHASE_INSERTION && ", ""), "watching", "other-games"),
    "any-phase-lobby": (("royale_phase() >= ROYALE_PHASE_INSERTION && ", ""), "watching", "lobby"),
    # (the view over the island in the drop for one still in the round)
    "overview-for-all": (("(royale_player_state(player_index) == ROYALE_PLAYER_NONE ? ROYALE_PHASE_INSERTION : "
                          "ROYALE_PHASE_PLAY)", "ROYALE_PHASE_INSERTION"), "cinema", "drop-overview"),
}


def generated(fault=None, part=None):
    royale = read("port/linux/game/royale.h")
    cinema = read("port/linux/game/royale_cinema.c")
    statement = re.search(r"boolean use_dead_camera =.*?;", read("source/camera/director.c"), re.S).group(0)
    texts = {
        "watching": function(read("port/linux/game/royale.c"), "royale_player_watching"),
        "director": "static boolean dead_camera_used(long player_index)\n{\n"
                    "\tstruct player_datum *player = player_get(player_index);\n\t" + statement +
                    "\n\n\treturn use_dead_camera;\n}\n",
        "cinema": function(cinema, "cinema_camera_mode"),
    }
    if fault:
        texts[part] = mutated(texts[part], *fault)
    enums = "\n".join((enum_with(royale, "ROYALE_PHASE_NONE = -1"), enum_with(royale, "ROYALE_PLAYER_NONE = -1"),
                       enum_with(cinema, "CINEMA_OVERVIEW")))
    return (("enums.inc", enums + "\n"), ("under_test.inc", "\n".join(texts.values())))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_watching", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, part, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_watching", generated(fault, part)), case)
    assert status == CHECK_FAILED, \
        f"royale_watching with a fault ({control}) passed '{case}': the test cannot see it"
