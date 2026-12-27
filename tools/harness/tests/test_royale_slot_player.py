"""Who holds each Royale slot (port/linux/game/royale.c's royale_take_player, the host's each tick): the same player
all match, so nothing of a living player's is touched; another in their place after the lobby starts with nothing of
the one who left. The host's tick asks before the rules' join, and both of royale.c's resets forget every holder."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["same-player", "another-player", "lobby"]

# a fault, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a living player cleared at every tick
    "cleared-each-tick": (("\tif (royale.slot_player[slot] == player_index)\n\t\treturn;\n", ""), "same-player"),
    # another's spawn asked for still owed to the new player
    "spawn-kept": (("\troyale.spawn_requested[slot] = FALSE;\n", ""), "another-player"),
    "holder-not-kept": (("\troyale.slot_player[slot] = player_index;\n", ""), "another-player"),
    # the lobby's players cleared as they come
    "lobby-cleared": (("\tif (royale.rules.phase == ROYALE_RULES_PHASE_LOBBY)\n\t\treturn;\n", ""), "lobby"),
}


def generated(fault=None):
    header = read("port/linux/game/royale_rules.h")
    code = function(read("port/linux/game/royale.c"), "royale_take_player")
    if fault:
        code = mutated(code, *fault)
    return (("rules.inc", header), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_slot_player", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_slot_player", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_slot_player with a fault ({control}) passed '{case}': the test cannot see it"


FORGET = "\t\troyale.slot_player[slot] = NONE;\n"
TAKE = "\t\t{\n\t\t\troyale_take_player(slot, iterator.datum_index);\n\t\t\troyale_rules_join(&royale.rules, slot);\n\t\t}\n"


def problems(royale):
    """What keeps a holder past their match, or lets a new one in unseen: [] if nothing."""
    found = [f"{name} keeps the slots' players" for name in ("royale_initialize_for_new_map", "royale_reset")
             if FORGET not in function(royale, name)]
    if function(royale, "royale_host_tick").count("\t\telse\n" + TAKE) != 1:
        found.append("the host's tick does not ask who holds the slot before the join")
    return found


def test_the_host_asks_and_the_resets_forget():
    assert problems(read("port/linux/game/royale.c")) == []


@pytest.mark.parametrize("name, before", [("royale_initialize_for_new_map", FORGET), ("royale_reset", FORGET),
                                          ("royale_host_tick", "\t\t\troyale_take_player(slot, iterator.datum_index);\n")])
def test_a_call_missing_is_seen(name, before):
    royale = read("port/linux/game/royale.c")
    text = function(royale, name)
    assert problems(royale.replace(text, mutated(text, before, ""))), f"{name} without its line went unseen"
