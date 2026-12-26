"""The real duel_rules_* (port/linux/game/duel_rules.c): Duel's rounds and line. Winner stays on and the loser goes to
the back; the challenger who wins becomes the champion; two players fight every round; every point is named by the
step alone (time up gives exactly one, to the healthier or on a tie the champion; a double death on one tick none; a
death outside the fight none); a fighter who leaves mid-fight gives the one left the round, and in the countdown voids
it; a waiting player who leaves keeps the line in order and a new one goes to the back; the fight's clock runs from both
fighters' units, and no unit in time voids the round; a dead fighter does not spawn again before the step; the pair of
starts nearest the band; what the host sends a client (read whole, or refused) and the client's own counts, put right
when they are far off."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["winner-stays", "challenger-wins", "two-players", "time-up", "time-up-one-point", "both-die", "leave-fighter",
         "leave-countdown", "leave-with-death", "leave-both", "leave-last", "leave-round-over", "leave-waiting", "join",
         "outside-fight", "late-spawn", "spawn-rule", "early-death", "start-pair", "wire", "wire-refused",
         "client-clock"]

# the interface the cases call, and the helpers it calls
FUNCTIONS = ["duel_rules_reset", "duel_rules_join", "duel_rules_leave", "duel_rules_died", "duel_rules_step",
             "duel_rules_waiting_place", "duel_rules_fighter_side", "duel_rules_fighter_may_spawn",
             "duel_rules_pick_starts", "duel_rules_write", "duel_rules_read", "duel_rules_write_clock",
             "duel_rules_read_clock", "duel_rules_take", "duel_rules_advance"]
HELPERS = ["duel_rules_valid_slot", "duel_rules_line_remove", "duel_rules_line_append", "duel_rules_line_take",
           "duel_rules_event_clear", "duel_rules_enter", "duel_rules_next_round", "duel_rules_round_over",
           "duel_rules_root", "duel_rules_slot_byte", "duel_rules_byte_slot", "duel_rules_put_word",
           "duel_rules_corrected"]

# a fault in each rule, the case that must catch it, and the message of the check it must fail at
NEGATIVE_CONTROLS = {
    # the winner sent to the back instead of the loser (the round's event still names the winner and the loser
    # rightly, so the fault is seen in the next round's pair, not in the event)
    "winner-to-back": (("\tif (to_back != NONE)\n\t{\n\t\tif (rules->fighter[0] == to_back)",
                        "\tif (winner != NONE && to_back != NONE)\n\t\tto_back = winner;\n"
                        "\tif (to_back != NONE)\n\t{\n\t\tif (rules->fighter[0] == to_back)"), "winner-stays",
                       "next A vs C"),
    # the champion kept after losing
    "champion-kept": (("\t\t\trules->fighter[0] = rules->fighter[1];\n\t\t\trules->fighter[1] = NONE;\n\t\t}\n"
                       "\t\telse if (rules->fighter[1] == to_back)",
                       "\t\t\trules->fighter[1] = NONE;\n\t\t}\n\t\telse if (rules->fighter[1] == to_back)"),
                      "challenger-wins", "next C vs B"),
    # the line emptied after a round
    "line-emptied": (("\t\tduel_rules_line_append(rules, to_back);\n\t}", "\t\trules->line_count = 0;\n\t}"),
                     "two-players", "no round began"),
    # time up: the lower health picked
    "lower-health-wins": (("short winner = health[1] > health[0] ? 1 : 0;",
                           "short winner = health[1] < health[0] ? 1 : 0;"), "time-up",
                          "the healthier wins"),
    # time up on equal healths not marked as a tie (the HUD and the log would call the champion the healthier)
    "tie-not-marked": (("event->tie = health[0] == health[1];", "event->tie = FALSE;"), "time-up",
                       "the equal healths' time up marked as a tie"),
    # every time up marked as a tie
    "always-a-tie": (("event->tie = health[0] == health[1];", "event->tie = TRUE;"), "time-up",
                     "the healthier's time up is no tie"),
    # time up: the whole event named, but the round left open (still FIGHT, the fighters kept, the clock back to its
    # start), so the loser's death the host then causes is decided as a kill: a second point
    "time-up-second-point": (("\t\t\tduel_rules_round_over(rules, rules->fighter[winner], rules->fighter[1 - winner], "
                              "DUEL_RULES_CAUSE_TIME_UP,\n\t\t\t\tevent);",
                              "\t\t\t{\n\t\t\t\tevent->type = DUEL_RULES_EVENT_ROUND_OVER;\n"
                              "\t\t\t\tevent->cause = DUEL_RULES_CAUSE_TIME_UP;\n"
                              "\t\t\t\tevent->round = rules->round;\n"
                              "\t\t\t\tevent->fighter[0] = rules->round_fighter[0];\n"
                              "\t\t\t\tevent->fighter[1] = rules->round_fighter[1];\n"
                              "\t\t\t\tevent->winner = rules->fighter[winner];\n"
                              "\t\t\t\tevent->loser = rules->fighter[1 - winner];\n"
                              "\t\t\t\trules->clock_ticks = 0;\n\t\t\t}"), "time-up-one-point",
                             "exactly one point for a time up"),
    # the fight's clock one tick longer: the case's loop of the clock's length ends with no time up, so the loser's
    # death that follows would be decided as a kill, unless the case checks how its loop ended
    "clock-one-tick-long": (("else if (++rules->clock_ticks >= timing->fight_ticks)",
                             "else if (++rules->clock_ticks > timing->fight_ticks)"), "time-up-one-point",
                            "the fight ended in a time up"),
    # the round decided at the first recorded death: the second of the tick's deaths counts for nothing
    "first-death-decides": (("\trules->died[side] = TRUE;", "\trules->died[side] = !rules->died[1 - side];"),
                            "both-die", "both died"),
    # nobody named the winner when a fighter leaves mid-fight
    "leaver-void": (("duel_rules_round_over(rules, rules->fighter[0], NONE, DUEL_RULES_CAUSE_LEFT, event);",
                     "duel_rules_round_over(rules, NONE, NONE, DUEL_RULES_CAUSE_LEFT, event);"), "leave-fighter",
                    "the one left wins"),
    # the leaver put in the line, who would be called up and never come
    "leaver-in-line": (("duel_rules_round_over(rules, rules->fighter[0], NONE, DUEL_RULES_CAUSE_LEFT, event);",
                        "duel_rules_round_over(rules, rules->fighter[0], rules->round_fighter[1], DUEL_RULES_CAUSE_LEFT, "
                        "event);"),
                       "leave-fighter", "B gone"),
    # the leaver not named as the loser
    "leaver-not-loser": (("event->loser = winner == NONE ? NONE :\n\t\trules->round_fighter[0] == winner ? "
                          "rules->round_fighter[1] : rules->round_fighter[0];",
                          "event->loser = winner != NONE ? to_back : NONE;"), "leave-fighter", "the one who left lost it"),
    # the same with nobody waiting: the one left called to fight the one gone, not left to wait
    "leaver-called-up": (("duel_rules_round_over(rules, rules->fighter[0], NONE, DUEL_RULES_CAUSE_LEFT, event);",
                          "duel_rules_round_over(rules, rules->fighter[0], rules->round_fighter[1], "
                          "DUEL_RULES_CAUSE_LEFT, event);"),
                         "leave-last", "A waits alone"),
    # the round's champion named the winner, gone or not
    "gone-winner": (("duel_rules_round_over(rules, rules->fighter[0], NONE, DUEL_RULES_CAUSE_LEFT, event);",
                     "duel_rules_round_over(rules, rules->round_fighter[0], NONE, DUEL_RULES_CAUSE_LEFT, event);"),
                    "leave-both", "both gone: no point"),
    # a winner who quits in the pause after the round kept as the champion
    "gone-champion-kept": (("if (side == NONE)\n\t\treturn;\n\t/* (a fighter: the step",
                            "if (side == NONE || rules->phase == DUEL_RULES_PHASE_ROUND_OVER)\n\t\treturn;\n"
                            "\t/* (a fighter: the step"), "leave-round-over", "B waits alone"),
    # a point for a quit before the fight
    "countdown-walkover": (("duel_rules_round_over(rules, NONE, NONE, DUEL_RULES_CAUSE_LEFT, event);",
                            "duel_rules_round_over(rules, rules->fighter[0], NONE, DUEL_RULES_CAUSE_LEFT, event);"),
                           "leave-countdown", "void in the countdown"),
    # a death of the same tick looked at before the leave, by sides that have moved
    "death-before-leave": (("if (rules->left)\n\t\t\tduel_rules_round_over(rules, rules->fighter[0]",
                            "if (rules->left && !rules->died[0] && !rules->died[1])\n"
                            "\t\t\tduel_rules_round_over(rules, rules->fighter[0]"), "leave-with-death",
                           "the one left's round"),
    # the champion's place kept empty: the one left never the champion
    "left-not-champion": (("\tif (side == 0)\n\t\trules->fighter[0] = rules->fighter[1];\n\trules->fighter[1] = NONE;",
                           "\trules->fighter[side] = NONE;"), "leave-fighter", "the challenger left wins"),
    # the line reversed on a leave
    "line-reversed": (("\tif (place != NONE)\n\t\tduel_rules_line_remove(rules, place);",
                       "\tif (place != NONE)\n\t{\n\t\tshort at;\n\n\t\tduel_rules_line_remove(rules, place);\n"
                       "\t\tfor (at = 0; at < rules->line_count / 2; at++)\n\t\t{\n"
                       "\t\t\tlong swap = rules->line[at];\n\n"
                       "\t\t\trules->line[at] = rules->line[rules->line_count - 1 - at];\n"
                       "\t\t\trules->line[rules->line_count - 1 - at] = swap;\n\t\t}\n\t}"), "leave-waiting",
                      "C then E"),
    # a new player joined at the front
    "joined-at-front": (("\t\treturn;\n\t}\n\tduel_rules_line_append(rules, slot);\n}",
                         "\t\treturn;\n\t}\n\t{\n\t\tshort at;\n\n"
                         "\t\tfor (at = rules->line_count++; at > 0; at--)\n"
                         "\t\t\trules->line[at] = rules->line[at - 1];\n\t\trules->line[0] = slot;\n\t}\n}"), "join",
                        "D at the back"),
    # a death recorded in any phase
    "phase-test-removed": (("if (side == NONE || rules->phase != DUEL_RULES_PHASE_FIGHT)", "if (side == NONE)"),
                           "outside-fight", "the fight starts"),
    # the clock started on entering FIGHT, not at both fighters' units
    "clock-at-fight-entry": (("\t\telse if (rules->phase_ticks >= timing->countdown_ticks)\n"
                              "\t\t\tduel_rules_enter(rules, DUEL_RULES_PHASE_FIGHT);",
                              "\t\telse if (rules->phase_ticks >= timing->countdown_ticks)\n"
                              "\t\t{\n\t\t\tduel_rules_enter(rules, DUEL_RULES_PHASE_FIGHT);\n"
                              "\t\t\trules->clock_started = TRUE;\n\t\t}"), "late-spawn",
                             "the clock starts with both units"),
    # a fighter dead this round spawned again before the step decides
    "dead-fighter-spawns": ((" && !rules->died[side] &&", " &&"), "spawn-rule", "a fighter dead this round"),
    # the other choice for a death before the clock starts: the round void, no point, the dead fighter to the back
    "early-death-void": (("\t\telse if (rules->died[0] || rules->died[1])\n\t\t{",
                          "\t\telse if (!rules->clock_started && (rules->died[0] || rules->died[1]))\n"
                          "\t\t\tduel_rules_round_over(rules, NONE, rules->died[0] ? rules->fighter[0] : "
                          "rules->fighter[1], DUEL_RULES_CAUSE_NO_SPAWN, event);\n"
                          "\t\telse if (rules->died[0] || rules->died[1])\n\t\t{"), "early-death",
                         "a death before the clock scores for the other"),
    # the band ignored: the first two starts
    "band-ignored": (("if (gap == best_gap && tie++ == pick)", "if (TRUE)"), "start-pair", "apart"),
    # (what the host sends) the round cut to a byte
    "round-cut": (("((unsigned long)buffer[4] << 16) |", "0 |"), "wire", "the round read"),
    # (a client) a left round's winner refused: no state read until the next round
    "left-winner-refused": (("buffer[8] > DUEL_RULES_CAUSE_NO_SPAWN ||", "buffer[8] > DUEL_RULES_CAUSE_NO_SPAWN || "
                             "(buffer[8] == DUEL_RULES_CAUSE_LEFT && buffer[10] != 0xFF) ||"), "wire",
                            "a left round's winner read"),
    # the line written without its room checked
    "line-unbounded": (("if (size < 13 + rules->line_count)", "if (size < 13)"), "wire", "written past its room"),
    # a player taken twice
    "twice-read": (("slot == NONE || seen[slot])", "slot == NONE)"), "wire-refused", "a fighter in the line"),
    # a slot past the players' taken
    "slot-unchecked": (("return value == 0xFF || value < DUEL_RULES_MAXIMUM_SLOTS;", "return TRUE;"), "wire-refused",
                       "a winner past the slots"),
    # (a client) its seconds jump to the host's with every state
    "always-snaps": (("return local < host - slack || local > host + slack ? host : local;", "return host;"),
                     "client-clock", "near the host's"),
    # (a client) never put right
    "never-put-right": (("return local < host - slack || local > host + slack ? host : local;", "return local;"),
                        "client-clock", "far off"),
    # (a client) the fight's start passed over: its own count kept
    "start-passed-over": (("local->round == host->round &&\n\t\tlocal->clock_started == host->clock_started;",
                           "local->round == host->round;"), "client-clock", "a clock just started"),
    # (a client) the fight's clock counting before it starts
    "clock-before-start": (("\tif (rules->clock_started)\n\t\trules->clock_ticks++;", "\trules->clock_ticks++;"), "client-clock",
                           "a clock not started counts"),
}


def generated(fault=None):
    header = read("port/linux/game/duel_rules.h")
    source = read("port/linux/game/duel_rules.c")
    code = "\n".join(function(source, name) for name in HELPERS + FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", header + "\n" + code),)


def test_every_function_called_by_a_case():
    """each function of the interface is called by the cases (tests/duel_rules.c), not only compiled"""
    cases = read("tools/harness/tests/duel_rules.c")
    missing = [name for name in FUNCTIONS if not re.search(r"\b" + name + r"\(", cases)]
    assert not missing, f"not called by any case: {missing}"


def test_every_function_taken():
    """every function duel_rules.c defines is taken, so a new rule cannot go untested"""
    source = read("port/linux/game/duel_rules.c")
    defined = set(re.findall(r"^(?:static )?\w[\w *]*?\b(duel_rules_\w+)\(\s*$", source, re.M))
    assert defined == set(FUNCTIONS + HELPERS), f"defined but not taken, or taken but gone: {defined ^ set(FUNCTIONS + HELPERS)}"


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("duel_rules", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    """each fault fails its case at the check its control names, not at another the fault happens to break first"""
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("duel_rules", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"duel_rules with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"duel_rules with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"
