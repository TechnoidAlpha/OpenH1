"""Glassed's log (port/linux/game/glassed_events.c) with the real rules: what each change of a slot's state writes, a
landing and a death on one tick, the gulag's waits and ways out, the causes of a death and who is credited, a slot
refilled, the end, the beacons, one word a value and no names, and nothing written but by a Glassed host in a game
really played."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["states", "landed-and-shot", "gulag-times", "gulag-ways", "out-without-a-death", "causes", "hit-and-by",
         "old-note", "silent-kill", "new-holder", "host-only", "no-names", "one-word", "second-round", "end", "beacons",
         "returns", "death-fire", "returns-agree", "followed"]

EVENTS = "port/linux/game/glassed_events.c"

# a fault and the case that must catch it
NEGATIVE_CONTROLS = {
    "gulag-win-is-a-landing": ("if (aboard && after == ROYALE_RULES_ALIVE)",
                               "if ((aboard || before == ROYALE_RULES_GULAG) && after == ROYALE_RULES_ALIVE)", "states"),
    # only the last state looked at: a lane's change waits for the next scan
    "once-a-tick": ("\tif (!glassed_events.begun)\n\t{",
                    "\tif (glassed_events.begun && by == _glassed_events_by_lane)\n\t\treturn;\n\tif (!glassed_events.begun)\n\t{",
                    "landed-and-shot"),
    "wait-from-the-fight": ("(fought != NONE ? fought : now) - entry->gulag_since", "now - entry->gulag_since",
                            "gulag-times"),
    "alone-is-a-kill": ('{ "kill", "time", "alone", "quit" }', '{ "kill", "time", "kill", "quit" }', "gulag-ways"),
    "out-by-death-only": ("\tif (events & _glassed_events_out)\n",
                          "\tif (events & _glassed_events_out && by == _glassed_events_by_death)\n", "out-without-a-death"),
    "fire-below-player": ("\tif (facts->beam)\n\t\treturn _glassed_events_cause_fire;\n",
                          "\tif (facts->beam && !facts->other)\n\t\treturn _glassed_events_cause_fire;\n", "causes"),
    "outright-below-fall": ("\tif (facts->outright)\n", "\tif (facts->outright && !facts->falling)\n", "causes"),
    "mate-is-an-enemy": ("\tif (facts->mate)\n\t\treturn _glassed_events_cause_mate;\n",
                         "\tif (facts->mate)\n\t\treturn _glassed_events_cause_player;\n", "causes"),
    "credit-is-the-hit": ("facts.noted && glassed_events.note.head, killer_slot, attacker,",
                          "facts.noted && glassed_events.note.head, attacker, attacker,", "hit-and-by"),
    "note-kept": ("facts.noted = glassed_events.note.slot == slot && glassed_events.note.tick == game_time_get();",
                  "facts.noted = glassed_events.note.slot != NONE;", "old-note"),
    "counted-always": ("counted = player->statistics.deaths > entry->deaths;", "counted = TRUE;", "silent-kill"),
    "holder-kept": ("\t\t\tentry->holder++;\n", "", "new-holder"),
    "result-after-the-clear": ("\t\treturn;\n\tglassed_events_leave(rules, slot);\n", "\t\treturn;\n", "new-holder"),
    "client-writes": ("royale_glassed() && !network_game_distributed_client() && !demo_playing()",
                      "royale_glassed() && !demo_playing()", "host-only"),
    "film-writes": ("royale_glassed() && !network_game_distributed_client() && !demo_playing()",
                    "royale_glassed() && !network_game_distributed_client()", "host-only"),
    "name-in-the-line": ('" slot=%ld holder=%ld squad=%d bot=%d lobby_deaths=%d lobby_kills=%d", slot,',
                         '" name=%s slot=%ld holder=%ld squad=%d bot=%d lobby_deaths=%d lobby_kills=%d", '
                         'glassed_events_player(entry->player)->name, slot,', "no-names"),
    "spaces-kept": ("word[length++] = *text == ' ' ||", "word[length++] = *text == 1 ||", "one-word"),
    "reset-forgets-the-notes": ("\tcsmemset(&glassed_events, 0, sizeof(glassed_events));\n",
                                "\tcsmemset(glassed_events.slots, 0, sizeof(glassed_events.slots));\n", "second-round"),
    "squad-out-again": ("\t\tglassed_events.placed[squad] = TRUE;\n", "", "end"),
    "draw-is-a-win": ('royale_rules_drawn(rules) > 0 ? "draw" :', "", "end"),
    # a return's landing without what they came back with, or a beacon's left out
    "return-keys-gulag-only": ("if (entry->way != _glassed_events_way_drop)",
                               "if (entry->way == _glassed_events_way_gulag)", "returns"),
    "heat-unsaid": ("royale_beam_burn_record(entry->player, &heat, &share, &back);", "heat = back = 0;\n\tshare = 0.0f;",
                    "death-fire"),
    "a-beacons-return-unseen": ("if (before == ROYALE_RULES_SPECTATING && after == ROYALE_RULES_IN_PELICAN)",
                                "if (before == ROYALE_RULES_SPECTATING && after == ROYALE_RULES_FALLING)", "returns-agree"),
    # one stood and dropped on one tick: the second change takes the first one's return back
    "the-drop-forgets-the-return": ("\tif (after == ROYALE_RULES_FALLING)\n\t\tentry->air_since = now;",
                                    "\tif (before == ROYALE_RULES_ALIVE && after == ROYALE_RULES_FALLING)\n"
                                    "\t\tentry->way = _glassed_events_way_drop;\n"
                                    "\tif (after == ROYALE_RULES_FALLING)\n\t\tentry->air_since = now;", "returns-agree"),
    "limit-kept": ('how == _glassed_events_how_alone && entry->limit ? entry->limit : "none"',
                   'entry->limit ? entry->limit : "none"', "gulag-times"),
    # a followed unit's death: the Covenant's side left out, any unit told, or the hold not kept
    "covenant-units-unsaid": ("group != _glassed_ai_group_marines && group != _glassed_ai_group_fought",
                              "group != _glassed_ai_group_marines", "followed"),
    "any-unit-told": ("group != _glassed_ai_group_marines && group != _glassed_ai_group_fought", "group == NONE",
                      "followed"),
    "hold-not-kept": ('glassed_events.fight_held = strcmp(what, "real") != 0;',
                      'glassed_events.fight_held = strcmp(what, "held") == 0;', "followed"),
    "broken-unsaid": ('\t\tglassed_events_beacon(rules, "broken", slot);\n\t\tglassed_events.slots[slot].beacon = NONE;\n',
                      "\t\tglassed_events.slots[slot].beacon = NONE;\n", "beacons"),
}


def without_includes(source):
    return re.sub(r"^#include .*$", "", source, flags=re.M)


def fire_code(fault=None):
    """the fire's step on a player (royale_beam.c), which reads the same states the log does"""
    beam = read("port/linux/game/royale_beam.c")
    code = "\n".join([enum_with(read("port/linux/game/royale.h"), "ROYALE_PLAYER_NONE = -1"),
                      structure(beam, "royale_beam_fire"), structure(beam, "royale_beam_burn"),
                      function(beam, "royale_beam_build_share"), function(beam, "royale_beam_burn_step")])
    return mutated(code, *fault) if fault else code


def generated(fault=None, fire_fault=None):
    rules = read("port/linux/game/royale_rules.h") + without_includes(read("port/linux/game/royale_rules.c"))
    code = read(EVENTS)
    if fault:
        code = mutated(code, *fault)
    header = read("port/linux/game/glassed_events.h")
    group = enum_with(read("port/linux/game/glassed_ai.h"), "_glassed_ai_group_squad = 0")
    return (("rules.inc", without_includes(rules)), ("fire.inc", fire_code(fire_fault)),
            ("events.inc", group + "\n" + without_includes(header) + without_includes(code)))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_events", generated()), case)
    assert status == 0, output


# the same for the fire's side of the two readings of a return
FIRE_CONTROLS = {
    "the-fire-misses-a-beacon": ((" || burn->state == ROYALE_PLAYER_SPECTATING) &&", ") &&"), "returns-agree"),
}


@pytest.mark.parametrize("control", FIRE_CONTROLS)
def test_fire_control(control):
    fault, case = FIRE_CONTROLS[control]
    status, output = run(build("glassed_events", generated(fire_fault=fault)), case)
    assert status == CHECK_FAILED, f"the fire with a fault ({control}) passed '{case}': the test cannot see it ({output})"


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    before, after, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_events", generated((before, after))), case)
    assert status == CHECK_FAILED, \
        f"glassed_events with a fault ({control}) passed '{case}': the test cannot see it ({output})"
