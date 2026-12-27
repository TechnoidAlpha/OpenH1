"""The order the gulag's lines depend on (port/linux/game/royale.c): in a tick the kit owed on a return is given
before the rides seat their riders, and a default winner's new body is seated before any objects move (the spawn comes
before the game type's update, the ride starts on the next match tick, which that update's clock has reached by the
insertion's tick, and the objects move after it); in the host's state the gulag's waits are written and read in one
place, after the AI's bytes and before the clock."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402

FILES = ("port/linux/game/royale.c", "source/game/game.c", "port/linux/game/royale_insertion.c")


def in_order(text, *marks):
    """every mark is there, each after the one before"""
    at = [text.find(mark) for mark in marks]
    return -1 not in at and at == sorted(at)


def problems(royale, game, insertion):
    found = []
    if not in_order(game, "players_update_before_game();)", "game_engine_update();)", "objects_update();)"):
        found.append("the objects move before the new body is seated")
    update = function(royale, "royale_update")
    if not in_order(update, "royale_host_tick();", "royale_insertion_tick();", "royale_gulag_tick();"):
        found.append("the rides' tick comes before the match clock's")
    if "ride->pelican.start_tick = royale_match_time() + 1;" not in function(insertion, "royale_insertion_ride"):
        found.append("the ride does not start on the next tick")
    if not in_order(update, "royale_loot_give_owed();", "royale_insertion_tick();"):
        found.append("the kit owed is not given before the riders are seated")
    write = function(royale, "royale_write_network_state")
    if not in_order(write, "glassed_ai_write_network_state(", "royale_gulag_write_waits(", "royale_rules_write_clock("):
        found.append("the waits are not written between the AI's bytes and the clock")
    taken = function(royale, "royale_read_network_state")
    if not in_order(taken, "glassed_ai_read_network_state(", "royale_gulag_read_waits(", "royale_rules_read_clock("):
        found.append("the waits are not read between the AI's bytes and the clock")
    return found


def test_order():
    assert problems(*(read(name) for name in FILES)) == []


WRITE = "waits_size = royale_gulag_write_waits(cursor, (long)(end - cursor));"
CLOCK = "clock_size = royale_rules_write_clock(&royale.rules, cursor, (long)(end - cursor));"
TAKE = "read = royale_gulag_read_waits(cursor, (long)(end - cursor));"
AI = "read = glassed_ai_read_network_state(cursor, (long)(end - cursor));"

# a fault each, its file among FILES and what it changes there: each must be seen
NEGATIVE_CONTROLS = {
    "ride-a-tick-late": (2, [("ride->pelican.start_tick = royale_match_time() + 1;",
                              "ride->pelican.start_tick = royale_match_time() + 2;")]),
    "spawn-after-the-lanes": (1, [("players_update_before_game();)", ";)")]),
    "kit-after-the-seat": (0, [("\troyale_loot_give_owed();\n\troyale_insertion_tick();\n",
                                "\troyale_insertion_tick();\n\troyale_loot_give_owed();\n")]),
    # the write moved below the clock's, and the read above the AI's
    "waits-after-the-clock": (0, [(WRITE, ";"), (CLOCK, CLOCK + "\n\t" + WRITE)]),
    "waits-read-before-the-ai": (0, [(TAKE, ";"), (AI, TAKE + "\n\t\t" + AI)]),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    at, changes = NEGATIVE_CONTROLS[control]
    texts = [read(name) for name in FILES]
    for before, after in changes:
        texts[at] = mutated(texts[at], before, after)
    assert problems(*texts), f"a fault ({control}) went unseen"
