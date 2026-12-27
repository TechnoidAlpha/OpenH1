"""The order the gulag's lines depend on in a tick (port/linux/game/royale.c's royale_update): the kit owed on a
return is given before the rides seat their riders."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402


def in_order(text, *marks):
    """every mark is there, each after the one before"""
    at = [text.find(mark) for mark in marks]
    return -1 not in at and at == sorted(at)


def problems(royale):
    found = []
    update = function(royale, "royale_update")
    if not in_order(update, "royale_loot_give_owed();", "royale_insertion_tick();"):
        found.append("the kit owed is not given before the riders are seated")
    return found


def test_order():
    assert problems(read("port/linux/game/royale.c")) == []


# a fault in royale.c each: it must be seen
NEGATIVE_CONTROLS = {
    "kit-after-the-seat": ("\troyale_loot_give_owed();\n\troyale_insertion_tick();\n",
                           "\troyale_insertion_tick();\n\troyale_loot_give_owed();\n"),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    assert problems(mutated(read("port/linux/game/royale.c"), *NEGATIVE_CONTROLS[control])), \
        f"a fault ({control}) went unseen"
