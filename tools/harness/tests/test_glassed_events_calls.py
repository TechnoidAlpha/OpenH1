"""Glassed's log is asked after every change of a slot's state (port/linux/game/royale.c), where a merge can lose a
call with nothing to say so; a death is written before the rules move; the killing blow is noted before anyone is told
of it (source/objects/damage.c); and glassed_events.c changes nothing and takes no random number."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import function, mutated, read  # noqa: E402

ROYALE = "port/linux/game/royale.c"
EVENTS = "port/linux/game/glassed_events.c"
DAMAGE = "source/objects/damage.c"
POOL = "port/linux/game/pool_watch.c"

SCAN = "glassed_events_scan(&royale.rules, royale.slot_player, _glassed_events_by_"

# royale.c's calls that move a slot's state, and the functions that may make them: the first three scan after them;
# the rest are called from the host's tick, which does
MOVERS = r"royale_rules_(?:set_state|died|leave|new_player|bring_back|tick)\("
FUNCTIONS = ["royale_set_player_state", "royale_player_killed_player", "royale_host_tick", "royale_take_player",
             "royale_beacon_call_finish", "royale_test_bring_back"]

# what must be there, in order, in each function
ORDERS = {
    "royale_set_player_state": ("royale_rules_set_state(", SCAN + "lane);"),
    "royale_player_killed_player": ("glassed_events_death(", "royale_rules_died(", SCAN + "death);"),
    "royale_host_tick": (
        "glassed_events_holder(", "royale_rules_leave(", "royale_take_player(slot,", "royale_rules_leave(",
        "royale_rules_leave(", SCAN + "leaver);", "royale_test_bring_back();", "royale_beacon_host_tick();",
        "glassed_events_beacons_held(", SCAN + "lane);", "royale_rules_died(", SCAN + "no_unit);", "royale_rules_died(",
        SCAN + "no_unit);", "royale_rules_tick(", SCAN + "rules_tick);", "glassed_events_tick("),
    "royale_beacon_call_start": ("glassed_events_beacon_call(",),
    "royale_beacon_call_finish": ("glassed_events_beacon_done(", "royale_rules_bring_back("),
}

# what would change the game, or take a random number
CHANGES = (r"random|royale_rules_(?:set_state|died|leave|new_player|tick|settle|bring_back|join|lethal)\(|unit_kill"
           r"|object_new|object_delete|royale_set_player_state|royale_request_spawn|datum_new|datum_delete")


def bare(source):
    """the code without its comments (a call left in one is no call)"""
    return re.sub(r"/\*.*?\*/", "", source, flags=re.S)


def definitions(source):
    """every function of a file, by name"""
    names = re.findall(r"^(?:static )?[\w *]+?\b(\w+)\(\s*[^;{}()]*\)\s*\{", source, re.M)
    return {name: bare(function(source, name)) for name in names}


def in_order(text, lines):
    at = 0
    for line in lines:
        found = text.find(line, at)
        if found < 0:
            return False
        at = found + len(line)
    return True


def problems(files):
    found = []
    royale = files[ROYALE]
    movers = [name for name, text in definitions(royale).items() if re.search(MOVERS, text)]
    for name in movers:
        if name not in FUNCTIONS:
            found.append(f"{name} moves a slot's state and nothing scans after it")
    for name, lines in ORDERS.items():
        text = bare(function(royale, name))
        scans = sum(line.startswith(SCAN) for line in lines)
        if not in_order(text, lines) or text.count(SCAN) != scans:
            found.append(f"{name}: a change of a slot's state is not followed by its scan, in order")
    damage = bare(function(files[DAMAGE], "object_cause_damage"))
    if not in_order(damage, ("glassed_events_killing_blow(", "object_damage_aftermath(\n")) or \
            damage.count("object_damage_aftermath(\n") != 1:
        found.append("the killing blow is noted after the death is told")
    if "pool_watch_log(line);" not in bare(function(files[EVENTS], "glassed_events_write")) or \
            "platform_log" in bare(function(files[EVENTS], "glassed_events_write")):
        found.append("an event's line is not added to the match log's file")
    if re.search(CHANGES, bare(files[EVENTS])):
        found.append("glassed_events.c changes the game or takes a random number")
    return found


def sources():
    return {path: read(path) for path in (ROYALE, EVENTS, DAMAGE, POOL)}


def test_every_change_is_scanned():
    assert problems(sources()) == []


BLOW = ("\t\t\t\t\tglassed_events_killing_blow(current_object_index, damage,\n"
        "\t\t\t\t\t\tdamage_definition->category == _damage_category_falling, head_hit);\n")

NEGATIVE_CONTROLS = {
    "scan-dropped": (ROYALE, "\t" + SCAN + "rules_tick);\n", ""),
    "no-unit-unscanned": (ROYALE, "\t\t\t" + SCAN + "no_unit);\n\t\t\tcontinue;\n", "\t\t\tcontinue;\n"),
    "death-told-late": (ROYALE, "\t\tglassed_events_death(&royale.rules, slot, royale_slot(killing_player_index));\n", ""),
    "leaver-unheard": (ROYALE, "\t\tglassed_events_holder(&royale.rules, royale.slot_player, slot, iterator.datum_index);\n",
                       ""),
    "events-take-a-seed": (EVENTS, "\tglassed_events.begun = TRUE;\n",
                           "\tglassed_events.begun = TRUE;\n\t(void)random_real(get_global_random_seed_address());\n"),
    "told-after": (DAMAGE, BLOW, ""),
    "events-not-filed": (EVENTS, "\tpool_watch_log(line);\n", "\tplatform_log(\"%s\", line);\n"),
    # a move made where nothing scans after it
    "mover-unknown": (ROYALE, "static void royale_downed_update(\n\tvoid)\n{\n",
                      "static void royale_downed_update(\n\tvoid)\n{\n\troyale_rules_leave(NULL);\n"),
}


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    path, before, after = NEGATIVE_CONTROLS[control]
    files = sources()
    files[path] = mutated(files[path], before, after)
    assert problems(files), f"a fault ({control}) went unseen"
