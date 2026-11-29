"""Kept checkpoints (#1443, port/linux/game/checkpoint_history.c): the label's bytes and its check (a label this build
cannot read, or of a build whose saved games are of another layout, is never loaded), a level's last 20 kept and the
pinned ones, and a kept checkpoint saved by host A with partner B loaded by host A with C and D
(network_coop.c's network_coop_game_started): C takes B's player, D joins, and the loaded state is a checkpoint of
the players now, so a team wipe right after the load reverts (checkpoint_players_match)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run, structure  # noqa: E402

HISTORY = "port/linux/game/checkpoint_history.c"
COOP = "port/linux/game/network_coop.c"

CASES = ["label", "other-build", "prune", "other-roster"]

# a fault in the code (the file it is in, the text and its replacement) and the case that must catch it
NEGATIVE_CONTROLS = {
    # (the loaded state not made a checkpoint of the players now: a team wipe after the load falls back to a respawn)
    "loaded-state-not-the-checkpoint": (COOP, ("again, it is the one loaded) */\n\tcheckpoint_history_skip_next();\n"
                                               "\tgame_state_save();\n",
                                               "again, it is the one loaded) */\n\tcheckpoint_history_skip_next();\n"),
                                        "other-roster"),
    "another-builds-label-taken": (HISTORY, ("\tif (label->allocation_size_checksum != allocation_size_checksum)\n"
                                             "\t\treturn _checkpoint_other_build;\n", ""), "other-build"),
}


def generated(control=None):
    history = read(HISTORY)
    coop = read(COOP)
    if control:
        path, fault, _ = NEGATIVE_CONTROLS[control]
        if path == HISTORY:
            history = mutated(history, *fault)
        else:
            coop = mutated(coop, *fault)
    valid = function(read("source/networking/network_game_manager.c"), "network_player_is_valid")
    text = "\n".join([
        function(history, "checkpoint_label_check"),
        function(history, "checkpoint_history_prune_choose"),
        structure(coop, "coop_checkpoint_players"),
        "static struct coop_checkpoint_players checkpoint_players;",
        "static boolean coop_continue_requested;",
        valid,
        function(coop, "network_coop_restore_players"),
        function(coop, "network_coop_checkpoint_saved"),
        function(coop, "checkpoint_players_match"),
        function(coop, "network_coop_continue_request"),
        function(coop, "network_coop_game_started"),
    ]) + "\n"
    return (("checkpoint_history.h", read("port/linux/game/checkpoint_history.h")), ("under_test.inc", text))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("checkpoint_history", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("checkpoint_history", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
