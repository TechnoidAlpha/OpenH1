"""Every way back into a Glassed match gives the same start kit and full health (port/linux/game/royale_loot.c's
royale_loot_give_kit and royale_loot_give_owed, with royale_gulag.c's royale_gulag_win): a beacon's call, a gulag fight
won and a gulag win by default. Royale's gulag winner keeps what they have."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run  # noqa: E402

CASES = ["three-ways", "once", "no-shields", "not-owed-when-out", "royale"]

# a fault, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a kit already given standing in the way of the one owed: a winner who keeps their body gets nothing
    "kitted-beats-owed": (("if (royale_loot.kit_owed[slot])\n\t\taction",
                           "if (royale_loot.kit_owed[slot] && royale_loot.kitted_unit[slot] != player->unit_index)\n\t\taction"),
                          "three-ways"),
    # the gulag's winner owed nothing: the gulag's pistol and its reserve kept
    "gulag-reserve-kept": (("royale_loot_owe_kit(player_index);\n\tif", ";\n\tif"), "three-ways"),
    "not-healed": (("royale_loot_restore(unit);", ";"), "three-ways"),
    "grenades-kept": (("unit->unit.grenade_counts[grenade] = 0;", ";"), "three-ways"),
    "given-every-tick": (("owed = royale_loot.kit_owed[slot];\n\troyale_loot.kit_owed[slot] = FALSE;",
                          "owed = royale_loot.kit_owed[slot];"), "once"),
    "shields-given-anyway": (("if (unit->object.maximum_shield_vitality > 0.0f)",
                              "if (unit->object.maximum_shield_vitality >= 0.0f)"), "no-shields"),
    "owed-for-ever": (("royale_loot.kit_owed[slot] = FALSE;\n\t\t}", ";\n\t\t}"), "not-owed-when-out"),
    "royale-refitted": (("if (royale_glassed())\n\t\troyale_loot_owe_kit", "if (TRUE)\n\t\troyale_loot_owe_kit"), "royale"),
}


def generated(fault=None):
    royale = read("port/linux/game/royale.h")
    header = read("port/linux/game/royale_loot.h")
    loot = read("port/linux/game/royale_loot.c")
    rules = "\n".join([
        enum_with(royale, "ROYALE_PHASE_NONE = -1"), enum_with(royale, "ROYALE_PLAYER_NONE = -1"),
        enum_with(header, "ROYALE_LOOT_ASSAULT_RIFLE = 0"), enum_with(header, "ROYALE_LOOT_KIT_LEAVE = 0"),
        enum_with(read("port/linux/game/royale_insertion.h"), "ROYALE_INSERTION_RIDE_GULAG = 0")])
    code = "\n".join([
        *(function(loot, name) for name in (
            "royale_loot_kit_action", "royale_loot_ration", "royale_loot_delete_weapons", "royale_loot_unit_armed",
            "royale_loot_restore", "royale_loot_give_kit", "royale_loot_owe_kit", "royale_loot_give_owed")),
        function(read("port/linux/game/royale_gulag.c"), "royale_gulag_win")])
    return ("rules.inc", rules), ("generated.inc", mutated(code, *fault) if fault else code)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_return_kit", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_return_kit", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_return_kit with a fault ({control}) passed '{case}': the test cannot see it ({output})"
