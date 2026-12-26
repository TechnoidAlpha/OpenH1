"""The host settles the round before it hears who left (port/linux/game/royale.c's royale_host_tick): in Glassed the last
tick's deaths decide the round at the next tick, so a winner who quits in between has still won alone. The settlement
below the leaves would make their win a draw (test_royale_rules.py holds the rules' side of it)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402

SETTLE = "royale_rules_settle(&royale.rules, &royale.settings);"
LEAVE = "royale_rules_leave("
# (below every leave of royale_host_tick)
AFTER_LEAVES = "royale_test_bring_back();"


def host_tick():
    return function(read("port/linux/game/royale.c"), "royale_host_tick")


def settles_first(text):
    """the settlement is asked for once, before anyone's leave is heard"""
    return text.count(SETTLE) == 1 and LEAVE in text and text.index(SETTLE) < text.index(LEAVE)


# the host's tick with the fault
NEGATIVE_CONTROLS = {
    "settle-after-leaves": lambda text: mutated(mutated(text, SETTLE, ";"), AFTER_LEAVES, SETTLE + "\n\t" + AFTER_LEAVES),
    "settle-gone": lambda text: mutated(text, SETTLE, ";"),
}


def test_the_host_settles_before_the_leaves():
    text = host_tick()
    assert settles_first(text), "royale_host_tick hears a leave before the round is settled: a winner who quits at once " \
        "would share the round as a draw"
    # (the control's place for it is below them all)
    assert text.rindex(LEAVE) < text.index(AFTER_LEAVES)


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    assert not settles_first(NEGATIVE_CONTROLS[control](host_tick())), \
        f"royale_host_tick with a fault ({control}) passed: the test cannot see it"
