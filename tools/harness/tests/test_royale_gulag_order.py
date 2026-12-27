"""The order the gulag's lines depend on in a tick (port/linux/game/royale.c's royale_update): the kit owed on a
return is given before the rides seat their riders, and a default winner's new body is seated before any objects move:
the spawn comes before the game type's update, the ride starts on the next match tick, which that update's clock has
reached by the insertion's tick, and the objects move after it."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402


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
    return found


FILES = ("port/linux/game/royale.c", "source/game/game.c", "port/linux/game/royale_insertion.c")


def test_order():
    assert problems(*(read(name) for name in FILES)) == []


# a fault each, and its file among FILES: it must be seen
NEGATIVE_CONTROLS = {
    "ride-a-tick-late": (2, "ride->pelican.start_tick = royale_match_time() + 1;",
                         "ride->pelican.start_tick = royale_match_time() + 2;"),
    "spawn-after-the-lanes": (1, "players_update_before_game();)", ";)"),
    "kit-after-the-seat": (0, "\troyale_loot_give_owed();\n\troyale_insertion_tick();\n",
                           "\troyale_insertion_tick();\n\troyale_loot_give_owed();\n"),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    at, before, after = NEGATIVE_CONTROLS[control]
    texts = [read(name) for name in FILES]
    texts[at] = mutated(texts[at], before, after)
    assert problems(*texts), \
        f"a fault ({control}) went unseen"
