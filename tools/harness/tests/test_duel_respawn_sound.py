"""A client's own player waiting to respawn (source/game/game_engine.c's game_engine_client_respawn_countdown): no
beeps nor respawn sound in a Duel, where they wait in line or for the round's countdown; the same sounds as ever
outside one."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["duel", "other-modes"]


def generated(fault=None):
    code = function(read("source/game/game_engine.c"), "game_engine_client_respawn_countdown")
    if fault:
        code = mutated(code, *fault)
    return (("generated.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("duel_respawn_sound", generated()), case)
    assert status == 0, output


def test_negative_control():
    # the Duel not looked at: a player in line hears the count
    status, output = run(build("duel_respawn_sound", generated(("\t\tduel_active() ||\n", ""))), "duel")
    assert status == CHECK_FAILED, output
    assert "a Duel plays 3 beeps and 1 respawn sounds" in output, output
