"""Glassed's Covenant and Marines in the game's own code: each hook is one call in a file of the game's (units.c, damage.c,
game_allegiance.c, game_engine.c), where a merge can lose it with nothing to say so, and the rules' own tests
(test_glassed_ai_rules.py) would still pass. Each is there once, in its function, in its place: what a dead guard holds
rationed before it drops it; the two sides' share of a hit after the game's own scaling and before it is dealt; who is an
enemy asked before the game's table; a player's team never the Covenant's. And the Marines turn on the player who hit one
of them, no other, and for no other group's sake.

And one that is not Glassed's own, but a ping of Glassed's reaches it: a squad-mate's feed draws its weapon in a slot
past the local players, and the director must never be asked of that slot (it halts the game)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402

UNITS = "source/units/units.c"
DAMAGE = "source/objects/damage.c"
ALLEGIANCE = "source/game/game_allegiance.c"
ENGINE = "source/game/game_engine.c"
AI = "port/linux/game/glassed_ai.c"
WEAPONS = "source/interface/first_person_weapons.c"
FILES = (UNITS, DAMAGE, ALLEGIANCE, ENGINE, AI, WEAPONS)

DROPS = "\tglassed_ai_unit_drops(unit_index);\n"
SHARE = "\tglassed_ai_damage(damage->owner_team_index, object_index, &total_damage);\n"
KILLED = "glassed_events_killing_blow(current_object_index, damage,"
ENEMY = "short glassed = glassed_ai_team_is_enemy(our_team_index, other_team_index);"
TEAM = "long team_index = glassed_ai_free_for_all_team(DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index));"
FEED = "!FIRST_PERSON_WEAPON_FEED_SLOT(local_player_index) &&\n\t\t\t\t"
PORT = "first_person_weapon_port_first_person(local_player_index) &&\n\t\t\t\t"
EYES = "dead_spectate_eyes_unit(local_player_index)==NONE;"

# what must be there, in order: the file, the function, the lines (each once), and what is wrong without them
ORDERS = [
    (UNITS, "unit_died", (DROPS, "\tunit_drop_inventory_weapons(unit_index);\n", "\tunit_drop_grenades(unit_index);\n"),
     "a dead guard's weapons and grenades are not rationed before they drop"),
    (DAMAGE, "object_cause_damage", ("total_damage *= game_difficulty_get_value(_game_difficulty_value_enemy_damage);", SHARE,
                                     "\tdamaged_object_count = 0;\n\tmaterial_effect_recorded = FALSE;\n"),
     "the Marines' and the Covenant's share of a hit is not taken between its scaling and its dealing"),
    (DAMAGE, "object_cause_damage", ("campaign_score_unit_killed(current_object_index,", KILLED,
                                     "\t\t\tobject_damage_aftermath(\n"),
     "the killing blow is not noted before the death is told"),
    (ALLEGIANCE, "game_team_is_enemy", (ENEMY, "if (glassed != NONE)", "result = (boolean)glassed;", "result = !BIT_VECTOR_TEST_FLAG("),
     "the Marines' friends and enemies are not asked before the game's table"),
    (ENGINE, "game_engine_player_added", (TEAM, "player->network_player_data.team_index =\n\t\t\t\t(char)team_index;",
                                          "player->team_index =\n\t\t\t\t(signed char)team_index;"),
     "a player alone can be on the Covenant's team"),
    (AI, "glassed_ai_provoke_scan", ("glassed_ai.tracked_group[tracked] != _glassed_ai_group_marines ||", "\t\t\tcontinue;\n\t\t}\n",
                                     "slot = glassed_ai_absolute(hit->player_index);",
                                     "glassed_ai.provoked[slot >> 3] |= (unsigned char)(1 << (slot & 7));"),
     "the Marines do not turn on the player who hit one of them, or turn for another group"),
    (AI, "glassed_ai_covenant_tick", ("if (glassed_ai.marines_placed)", "\t\t\tglassed_ai_provoke_scan();\n"),
     "nothing looks for a player who hits a Marine"),
    (WEAPONS, "first_person_weapon_update", ("boolean in_first_person= " + FEED + PORT + EYES,),
     "a feed's slot is asked of the director"),
]


def bare(source):
    """the code without its comments (a call left in one is no call)"""
    return re.sub(r"/\*.*?\*/", "", source, flags=re.S)


def problems(files):
    """what a merge, or a slip, has undone: [] if nothing"""
    found = []
    for path, inside, lines, wrong in ORDERS:
        text = bare(function(files[path], inside))
        places = [text.find(line) for line in lines]
        once = all(text.count(line) == 1 for line in lines)
        if not once or places != sorted(places):
            found.append(f"{path}, {inside}: {wrong}")
    return found


def sources():
    return {path: read(path) for path in FILES}


def test_every_hook_is_in_its_place():
    assert problems(sources()) == []


# a fault, the file it is in, and the words of the one problem it must be seen as
NEGATIVE_CONTROLS = {
    "drops-lost": (UNITS, DROPS, "", "not rationed"),
    "drops-in-a-comment": (UNITS, DROPS, "\t/* glassed_ai_unit_drops(unit_index);\n */\n", "not rationed"),
    "drops-late": (UNITS, DROPS + "\tunit_drop_inventory_weapons(unit_index);\n",
                   "\tunit_drop_inventory_weapons(unit_index);\n" + DROPS, "not rationed"),
    "share-lost": (DAMAGE, SHARE, "", "share of a hit"),
    "share-of-the-attacker": (DAMAGE, SHARE, SHARE.replace("object_index, &", "damage->owner_object_index, &"), "share of a hit"),
    "blow-unnoted": (DAMAGE, KILLED, "(void)(current_object_index, damage,", "not noted before"),
    "enemy-unasked": (ALLEGIANCE, ENEMY, "short glassed = NONE;", "not asked before"),
    "enemy-unheard": (ALLEGIANCE, "result = (boolean)glassed;", "result = TRUE;", "not asked before"),
    "team-its-slot": (ENGINE, TEAM, "long team_index = DATUM_INDEX_TO_ABSOLUTE_INDEX(player_index);", "Covenant's team"),
    "scan-another-field": (AI, "slot = glassed_ai_absolute(hit->player_index);", "slot = glassed_ai_absolute(hit->object_index);",
                           "the player who hit"),
    "scan-any-group": (AI, "if (glassed_ai.tracked_group[tracked] != _glassed_ai_group_marines || glassed_ai.tracked_body_read[tracked] ||",
                       "if (glassed_ai.tracked_body_read[tracked] ||", "the player who hit"),
    "scan-never": (AI, "\t\t\tglassed_ai_provoke_scan();\n", "", "nothing looks"),
    "feed-unguarded": (WEAPONS, FEED + PORT, PORT, "feed's slot"),
    "feed-guard-late": (WEAPONS, FEED + PORT, PORT + FEED, "feed's slot"),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    path, before, after, message = NEGATIVE_CONTROLS[control]
    files = sources()
    files[path] = mutated(files[path], before, after)
    found = problems(files)
    assert len(found) == 1 and message in found[0], f"a fault ({control}) went unseen, or was seen as another: {found}"
