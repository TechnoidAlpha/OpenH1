"""The real Royale rules (port/linux/game/royale_rules.c): squads of two drawn from the seed, a lethal hit downing
a player with a squadmate standing, a squadmate's held revive (and only theirs, and one let go starting over), a
bleed-out credited to the downer, the gulag asked of every death, squads placed as they go out, the endgame, the
last squad's win and the results' end; Glassed's draw (the last squads out on the same tick share the round, Royale's
rule unchanged; a leave, a gulag death and a lane's word in the settlement's window; the endgame from the event);
Glassed's bring-back (only a SPECTATING slot whose squad is in the fight, in PLAY or ENDGAME, with the setting);
a player who takes a leaver's slot after the lobby (nothing of the leaver's kept)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["squads", "revive", "bleed-out", "gulag", "results", "downed-rule", "lane-states", "clock", "network",
         "take", "no-downs", "solos", "solos-limit", "leave-watching", "draw-two", "draw-three",
         "draw-leave", "draw-gulag", "draw-set-state", "draw-endgame", "bring-back", "lone-squad",
         "none-left", "new-player", "new-player-in-fight"]

# a fault in each rule, and the case that must catch it
NEGATIVE_CONTROLS = {
    "revive-not-reset": (("if (entry->reviver != (byte)by)\n\t\t\t\tentry->revive_ticks = 0;", ";"), "revive"),
    "anyone-revives": (("by != mate || ", ""), "revive"),
    "placed-one-low": (("rules->placement[squad] = (byte)(alive + 1);", "rules->placement[squad] = alive;"),
                       "results"),
    "last-of-squad-downed": (("return mate != NONE && royale_rules_standing(rules->slots[mate].state) &&",
                              "return mate != NONE &&"), "bleed-out"),
    # (the client's old guess: any squadmate) a down when the squadmate is in the gulag
    "mate-in-gulag-revives": (("rules->slots[mate].state != ROYALE_RULES_GULAG;\n}", "TRUE;\n}"), "downed-rule"),
    # a landing that stands the downed (the lanes' moves unchecked)
    "landing-stands-downed": ((" || rules->slots[slot].state == ROYALE_RULES_DOWNED))", "))"), "lane-states"),
    # a client whose clock stands still
    "client-clock-frozen": (("\trules->match_time++;\n\trules->phase_time = rules->match_time - rules->phase_start;",
                             "\trules->phase_time = rules->match_time - rules->phase_start;"), "clock"),
    # a client bleeding out while revived
    "client-bleeds-in-revive": (("\t\telse if (entry->downed_ticks > 0)\n\t\t\tentry->downed_ticks--;",
                                 "\t\tif (entry->downed_ticks > 0)\n\t\t\tentry->downed_ticks--;"), "clock"),
    # ENDGAME's start taken as PLAY's
    "play-start-moves": (("rules->play_start == NONE)\n\t\trules->play_start = rules->match_time;",
                          "TRUE)\n\t\trules->play_start = rules->match_time;"), "clock"),
    # the clock in the discrete part: it changes every tick, resent all the time
    "clock-in-discrete": (("cursor = royale_rules_put_long(cursor, rules->phase_start);\n\tcursor = royale_rules_put_long(cursor, rules->play_start);\n\t*cursor++ = (byte)count;",
                           "cursor = royale_rules_put_long(cursor, rules->phase_time);\n\tcursor = royale_rules_put_long(cursor, rules->play_start);\n\t*cursor++ = (byte)count;"),
                          "network"),
    # a squad past the count taken
    "squad-unchecked": (("(entry->squad != SLOT_NONE && entry->squad >= rules->squad_count) ||", ""), "network"),
    # the Reclaimer's result not sent: every client shows none
    "reclaimer-not-sent": (("\t\t*cursor++ = entry->reclaimer;\n", "\t\t*cursor++ = 0;\n"), "network"),
    # a win not recorded
    "reclaimer-win-lost": (("ROYALE_RULES_RECLAIMER_LOST : ROYALE_RULES_RECLAIMER_WON;",
                            "ROYALE_RULES_RECLAIMER_LOST : ROYALE_RULES_RECLAIMER_NONE;"), "gulag"),
    # every state snaps a client's clock (it steps)
    "take-always-snaps": (("return snap || local < host - slack || local > host + slack ? host : local;",
                           "return host;"), "take"),
    "gulag-not-told": (("if (gulag && gulag(slot, killer_slot) && !in_gulag)",
                        "if (!in_gulag && gulag && gulag(slot, killer_slot))"), "gulag"),
    # Glassed's no downs ignored: a lethal hit downs as in Royale
    "glassed-downs": (("if (settings->no_downs || !royale_rules_can_be_downed(rules, slot))",
                       "if (!royale_rules_can_be_downed(rules, slot))"), "no-downs"),
    # Glassed's squads of one drawn as pairs
    "solos-paired": (("size = settings->squad_size == 1 && count <= ROYALE_RULES_MAXIMUM_SQUADS ? 1 : ROYALE_RULES_SQUAD_SIZE;",
                      "size = ROYALE_RULES_SQUAD_SIZE;"), "solos"),
    # the last squad never drawn: the most solos there is room for play in twos
    "squad-limit-short": (("count <= ROYALE_RULES_MAXIMUM_SQUADS ?", "count < ROYALE_RULES_MAXIMUM_SQUADS ?"),
                          "solos-limit"),
    # more solos than squads each given a squad of their own, past the arrays
    "solos-past-limit": (("settings->squad_size == 1 && count <= ROYALE_RULES_MAXIMUM_SQUADS ?", "settings->squad_size == 1 ?"),
                         "solos-limit"),
    # (Glassed's) one out watching who left still waited for
    "watcher-kept": (("if (settings->draws && rules->slots[slot].state == ROYALE_RULES_SPECTATING)", "if (FALSE)"),
                     "leave-watching"),
    # Royale's changed too
    "watcher-royale": (("if (settings->draws && rules->slots[slot].state == ROYALE_RULES_SPECTATING)",
                        "if (rules->slots[slot].state == ROYALE_RULES_SPECTATING)"), "leave-watching"),
    # (Glassed's draw) a winner named among the squads that drew
    "draw-winner-kept": (("\t\t\tif (settings->draws && placed_first > 1)\n\t\t\t\trules->winner = SLOT_NONE;\n", ""),
                         "draw-two"),
    # the round decided at the first of the tick's deaths, as Royale's
    "draw-decided-at-once": (("\tif (!settings->draws)\n\t{\n\t\troyale_rules_place_squads(rules, settings);",
                              "\tif (TRUE)\n\t{\n\t\troyale_rules_place_squads(rules, settings);"), "draw-two"),
    # the places and the round never settled
    "draw-never-settled": (("\t/* (with draws, the last tick's events placed and the round decided) */\n"
                            "\troyale_rules_settle(rules, settings);\n", ""), "draw-two"),
    # a draw of two squads not told
    "drawn-two-untold": (("return drawn > 1 ? drawn : 0;", "return drawn > 2 ? drawn : 0;"), "draw-two"),
    # a draw of three told as two
    "drawn-three-capped": (("return drawn > 1 ? drawn : 0;", "return drawn > 1 ? 2 : 0;"), "draw-three"),
    # a settlement asked for that settles nothing: a leave after the last deaths shares the round
    "settle-skipped": (("void royale_rules_settle(\n\tstruct royale_rules *rules,\n\tstruct royale_rules_settings const *settings)\n{\n\tif (settings->draws)",
                        "void royale_rules_settle(\n\tstruct royale_rules *rules,\n\tstruct royale_rules_settings const *settings)\n{\n\tif (settings->draws && rules->phase == 0xEE)"),
                       "draw-leave"),
    # a leave deciding the round at once: two who leave together do not share it
    "leave-decided-at-once": (("\trules->slots[slot].state = ROYALE_RULES_ELIMINATED;\n\troyale_rules_count_squads(rules, settings);",
                               "\trules->slots[slot].state = ROYALE_RULES_ELIMINATED;\n\troyale_rules_place_squads(rules, settings);"),
                              "draw-leave"),
    # a death in the gulag deciding the round at once
    "gulag-death-at-once": (("\troyale_rules_count_squads(rules, settings);\n}\n\nvoid royale_rules_leave(",
                             "\tif (in_gulag)\n\t\troyale_rules_place_squads(rules, settings);\n\telse\n\t\troyale_rules_count_squads(rules, settings);\n}\n\nvoid royale_rules_leave("),
                            "draw-gulag"),
    # a lane's word deciding the round at once
    "set-state-at-once": (("\troyale_rules_count_squads(rules, settings);\n}\n\n/* the squads drawn",
                           "\troyale_rules_place_squads(rules, settings);\n}\n\n/* the squads drawn"),
                          "draw-set-state"),
    # the endgame left to the settlement, a tick late
    "endgame-at-settlement": (("\trules->squads_alive = alive;\n\tif (rules->phase == ROYALE_RULES_PHASE_PLAY && alive > 1 && alive <= settings->endgame_squads)\n\t\troyale_rules_set_phase(rules, ROYALE_RULES_PHASE_ENDGAME);\n}",
                               "\trules->squads_alive = alive;\n}"),
                              "draw-endgame"),
    # (Glassed's bring-back) Royale's settings bringing one back
    "bring-back-setting-ignored": (("if (!settings->bring_back || !royale_rules_valid_slot(slot) ||",
                                    "if (!royale_rules_valid_slot(slot) ||"), "bring-back"),
    # any state brought back (the gulag's, the eliminated)
    "bring-back-any-state": (("if (entry->state != ROYALE_RULES_SPECTATING || entry->squad == SLOT_NONE ||",
                              "if (entry->squad == SLOT_NONE ||"), "bring-back"),
    # any phase (the drop, the results)
    "bring-back-any-phase": (("(rules->phase != ROYALE_RULES_PHASE_PLAY && rules->phase != ROYALE_RULES_PHASE_ENDGAME))\n"
                              "\t{\n\t\treturn FALSE;\n\t}\n\tentry = &rules->slots[slot];",
                              "FALSE)\n\t{\n\t\treturn FALSE;\n\t}\n\tentry = &rules->slots[slot];"), "bring-back"),
    # a squad with no one in the fight
    "bring-back-squad-unchecked": (("\t\t!royale_rules_squad_alive(rules, entry->squad))", "\t\tFALSE)"), "bring-back"),
    # brought back standing, not aboard
    "bring-back-standing": (("\tentry->state = ROYALE_RULES_IN_PELICAN;\n\tentry->downed_by = SLOT_NONE;",
                             "\tentry->state = ROYALE_RULES_ALIVE;\n\tentry->downed_by = SLOT_NONE;"), "bring-back"),
    # (Glassed's) a lone squad out and the round left going, as before
    "lone-squad-goes-on": (("\t\telse if (settings->draws && !alive && rules->squad_count == 1)", "\t\telse if (FALSE)"),
                           "lone-squad"),
    # a lone squad's round over while it stands
    "lone-squad-ends-standing": (("\t\telse if (settings->draws && !alive && rules->squad_count == 1)",
                                  "\t\telse if (settings->draws && rules->squad_count == 1)"), "lone-squad"),
    # Royale's lone squad ended too
    "lone-squad-royale-ends": (("\t\telse if (settings->draws && !alive && rules->squad_count == 1)",
                                "\t\telse if (!alive && rules->squad_count == 1)"), "lone-squad"),
    # a game of no squads ended at once (an empty lobby's rounds cycled)
    "no-squads-ends": (("\t\telse if (settings->draws && !alive && rules->squad_count == 1)",
                        "\t\telse if (settings->draws && !alive)"), "lone-squad"),
    # (Glassed's) an empty lobby's clock run out all the same
    "empty-lobby-runs-out": (("\t\tif (settings->draws && !royale_rules_anyone_joined(rules))", "\t\tif (FALSE)"),
                             "lone-squad"),
    # the lobby held but its start left behind (each machine's clock its own)
    "empty-lobby-start-kept": (("\t\t\trules->phase_start = rules->match_time;\n\t\t\trules->phase_time = 0;",
                                "\t\t\trules->phase_time = 0;"), "lone-squad"),
    # the match clock left running through the wait
    "empty-lobby-clock-runs": (("\t\t\trules->match_time--;\n", ""), "lone-squad"),
    # Royale's empty lobby held too
    "empty-lobby-royale-held": (("\t\tif (settings->draws && !royale_rules_anyone_joined(rules))",
                                 "\t\tif (!royale_rules_anyone_joined(rules))"), "lone-squad"),
    # the lone squad's player in the gulag counted out: the round over while they fight there
    "lone-squad-gulag-out": (("\treturn state == ROYALE_RULES_SPECTATING || state == ROYALE_RULES_ELIMINATED || "
                              "state == ROYALE_RULES_NONE;",
                              "\treturn state == ROYALE_RULES_SPECTATING || state == ROYALE_RULES_ELIMINATED || "
                              "state == ROYALE_RULES_NONE || state == ROYALE_RULES_GULAG;"), "lone-squad"),
    # (the lone squad's end, its screens and log line) a draw of two squads read as it
    "none-left-any-count": (("&& rules->winner == SLOT_NONE && rules->squad_count == 1;", "&& rules->winner == SLOT_NONE;"),
                            "none-left"),
    # a lone squad standing read as it
    "none-left-any-phase": (("return rules->phase >= ROYALE_RULES_PHASE_RESULTS && rules->winner == SLOT_NONE && ",
                             "return rules->winner == SLOT_NONE && "), "none-left"),
}

# a fault in royale_rules_new_player alone (its lines are other functions' too), and the case that must catch it
NEW_PLAYER_CONTROLS = {
    # the leaver's squad kept: a win of a round never played
    "squad-kept": (("\tentry->squad = SLOT_NONE;\n", ""), "new-player"),
    "kills-kept": (("\tentry->kills = 0;\n", ""), "new-player"),
    "gulag-kept": (("\tentry->reclaimer = ROYALE_RULES_RECLAIMER_NONE;\n", ""), "new-player"),
    # a slot of the lobby cleared
    "lobby-cleared": ((" || rules->phase == ROYALE_RULES_PHASE_LOBBY", ""), "new-player"),
    # the squad not counted without its leaver: their mate waits for good
    "not-left-first": (("\troyale_rules_leave(rules, settings, slot, NULL);\n", ""), "new-player-in-fight"),
    # the leaver's down the new player's kill
    "downer-kept": (("\t\t\trules->slots[other].downed_by = SLOT_NONE;\n", "\t\t\t;\n"), "new-player-in-fight"),
}


def generated(fault=None, name=None):
    header = read("port/linux/game/royale_rules.h")
    body = re.sub(r'^#include "(royale_rules|cseries)\.h"$', "", read("port/linux/game/royale_rules.c"), flags=re.M)
    if fault and name:
        text = function(body, name)
        body = body.replace(text, mutated(text, *fault))
    elif fault:
        body = mutated(body, *fault)
    return (("royale_rules.inc", header + "\n" + body),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_rules", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_rules", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_rules with a fault ({control}) passed '{case}': the test cannot see it"


@pytest.mark.parametrize("control", NEW_PLAYER_CONTROLS)
def test_new_player_negative_control(control):
    fault, case = NEW_PLAYER_CONTROLS[control]
    status, output = run(build("royale_rules", generated(fault, "royale_rules_new_player")), case)
    assert status == CHECK_FAILED, \
        f"royale_rules with a fault ({control}) passed '{case}': the test cannot see it"
