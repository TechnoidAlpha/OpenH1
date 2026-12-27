"""The real fire on Glassed's own AI (glassed_ai.c's glassed_ai_fire, royale_beam.c's royale_beam_burn_unit and the hit
it shares with the players' fire): the Covenant and the Marines behind the front die in the time a player
does, the Hunters in the boss's share of the rate, and those ahead of it are not touched; each is hit once a second on a tick of its own, so a front that takes them
all ends three in a tick at most; never a unit a player has, never on a client, and only while the fire burns players
(PLAY and ENDGAME). And the Hunters' fall by it: the last of them taken by the fire leaves no prize and names no player,
the feed says so, and a client that takes the host's state shows the same line; the last by a player, or by anything else,
leaves the prize and the line it always did."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["burns", "once-a-second", "spread", "players-safe", "host-only", "flag", "last-hunter",
         "unit-group", "prize", "told"]

# the code taken apart, and the case that must catch each fault
NEGATIVE_CONTROLS = {
    # the match log not told of a Hunter's death, the prize's placing, its taking, or that there is none
    "hunter-untold": (("glassed_events_hunter(royale_rules_now()", "untold(royale_rules_now()"), "told"),
    "placing-untold": (('glassed_events_prize(royale_rules_now(), glassed_ai.prize != NONE ? "placed" : "none", name,',
                        'untold(royale_rules_now(), "", name,'), "told"),
    "taking-untold": (('glassed_events_prize(royale_rules_now(), "taken",', 'untold(royale_rules_now(), "taken",'), "told"),
    "gone-untold": (("glassed_events_prize(royale_rules_now(), nearest != NONE",
                     "untold(royale_rules_now(), nearest != NONE"), "told"),
    "no-prize-untold": (('glassed_events_prize(royale_rules_now(), "none",', 'untold(royale_rules_now(), "none",'), "told"),
    # the feed's line logged as the screens have it, the player's name in it
    "name-in-the-line": (("if (!fire && name[0])", "if (!fire && name[0] == 1)"), "last-hunter"),
    # a followed unit's group read as the first one's
    "group-of-the-first": (("return glassed_ai.tracked_group[tracked];\n", "return glassed_ai.tracked_group[0];\n"),
                           "unit-group"),
    # an object not followed taken for a squad's
    "unfollowed-is-a-squad": (("return glassed_ai.tracked_group[tracked];\n\t}\n\treturn NONE;",
                               "return glassed_ai.tracked_group[tracked];\n\t}\n\treturn _glassed_ai_group_squad;"),
                              "unit-group"),
    # every unit burnt on one tick: a surge over them all ends them all at once
    "all-at-once": (("(time + tracked) % TICKS_PER_SECOND", "time % TICKS_PER_SECOND"), "spread"),
    # a second's share each tick
    "each-tick": (("(time + tracked) % TICKS_PER_SECOND != 0 || ", ""), "once-a-second"),
    # the fire everywhere
    "ahead-of-the-fire": (("\tif (royale_beam_depth(&position) <= 0.0f)\n\t\treturn FALSE;\n", ""), "burns"),
    # the fire's hit not asked of the rule: the Hunters burnt as fast as the rest
    "share-unasked": (("glassed_ai_fire_share(glassed_ai_boss_index(glassed_ai.tracked_unit[tracked]) != NONE)",
                       "1.0f"), "burns"),
    # every unit asked for as the boss's
    "everyone-the-boss": (("glassed_ai_boss_index(glassed_ai.tracked_unit[tracked]) != NONE", "TRUE"), "burns"),
    # a tick's share of the fire a second
    "a-tick-share": (("royale_beam.status.damage_per_second * seconds", "royale_beam.status.damage_per_second / 30.0f"),
                     "burns"),
    # a unit a player has burnt twice over, or one in the gulag under the burning land
    "player-burnt": ((" || unit->unit.player_index != NONE", ""), "players-safe"),
    # a client dealing its host's damage again
    "client-burns": (("network_game_distributed_client() || ", ""), "host-only"),
    # the fire still burning once the match is over
    "at-results": (("(phase != ROYALE_PHASE_PLAY && phase != ROYALE_PHASE_ENDGAME)", "FALSE"), "host-only"),
    # a player who hit it just before the fire's last blow named the killer
    "late-credit": (("slot = fire || killer == NONE ?", "slot = killer == NONE ?"), "last-hunter"),
    # either Hunter's death by fire costs the prize, not the last one's
    "first-not-last": (("glassed_ai.boss_fire = fire;", "glassed_ai.boss_fire = glassed_ai.tracked_fire[0] || "
                        "glassed_ai.tracked_fire[1];"), "last-hunter"),
    # the prize placed in the fire all the same
    "prize-anyway": (("glassed_ai.prize_placed,\n\t\tglassed_ai.boss_fire))", "glassed_ai.prize_placed, FALSE))"), "last-hunter"),
    # the old line for the fire's fall
    "line-unsaid": (("if (fire)\n\t\tusnprintf", "if (FALSE)\n\t\tusnprintf"), "last-hunter"),
    # a client left with the old line
    "client-line": (("glassed_ai.boss_fire = glassed_ai_boss_fire_took(glassed_ai.state_boss_down, "
                     "glassed_ai.state_boss_killer,\n\t\t\tglassed_ai.state_prize);", "glassed_ai.boss_fire = FALSE;"),
                    "last-hunter"),
    # the prize marked after it was taken, or marked by the fall with no prize
    "prize-after-taken": (("boolean taken = network_game_distributed_client() ? glassed_ai.host_prize_taken : "
                           "glassed_ai.prize_taken;", "boolean taken = FALSE;"), "prize"),
    "prize-from-fall": (("if (!glassed_ai_prize_marked(glassed_ai.prize != NONE, taken, object != NULL,",
                         "if (!glassed_ai_prize_marked(TRUE, taken, TRUE,"), "prize"),
    # (a client's) the host's word of the taking not heeded, or a first state's number taken for news
    "host-taking-lost": (("glassed_ai.host_prize_taken |= glassed_ai.state_prize_taken;", ";"), "prize"),
    "line-late-joiner": (("if (glassed_ai.state_boss_taken)\n\t\t\tglassed_ai.prize_since",
                          "glassed_ai.prize_since"), "prize"),
    # no line for a prize just placed
    "line-never-started": (("if (glassed_ai.prize != NONE)\n\t\tglassed_ai.prize_since = royale_match_time();", ";"), "prize"),
    # any unit hit by the fire taken for one it ended
    "hit-is-death": (("return !unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit);", "return TRUE;"), "flag"),
}


def define(source, name):
    return re.search(r"^#define " + name + r"\b.*$", source, re.M).group(0)


def generated(fault=None):
    ai = read("port/linux/game/glassed_ai.c")
    beam = read("port/linux/game/royale_beam.c")
    royale = read("port/linux/game/royale.h")
    rules = read("port/linux/game/glassed_ai_rules.c")
    header = "\n".join([
        read("port/linux/game/glassed_ai_rules.h"),
        define(read("port/linux/include/halo_port_limits.h"), "HALO_PORT_MAXIMUM_NETWORK_PLAYERS"),
        define(royale, "ROYALE_MAXIMUM_PLAYERS"),
        define(royale, "ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH"),
        enum_with(royale, "ROYALE_PHASE_LOBBY"),
        structure(royale, "royale_glassed_boss"),
        define(beam, "ROYALE_BEAM_DAMAGE_SCALE"),
        # (the lane's own state, whole)
        define(ai, "GLASSED_AI_MAXIMUM_TRACKED"),
        define(ai, "GLASSED_AI_BOSS_UNITS"),
        define(ai, "GLASSED_AI_BOSS_STATE_BYTES"),
        define(ai, "GLASSED_AI_BOSS_STATE_FELL"),
        define(ai, "GLASSED_AI_BOSS_STATE_TAKEN"),
        define(ai, "GLASSED_AI_BOSS_PRIZE_SEED"),
        enum_with(read("port/linux/game/glassed_ai.h"), "_glassed_ai_group_squad"),
        re.search(r"^static struct\n\{\n.*?\n\} glassed_ai;\n", ai, re.M | re.S).group(0),
    ]) + "\n"
    code = "\n".join([function(rules, name) for name in [
        "glassed_ai_boss_prize_due", "glassed_ai_boss_fire_took", "glassed_ai_boss_feed_due", "glassed_ai_boss_feed_taken",
        "glassed_ai_boss_killer", "glassed_ai_fire_share", "glassed_ai_prize_marked", "glassed_ai_prize_line_due"]] +
                     [function(beam, name) for name in ["royale_beam_hit", "royale_beam_burn_unit"]] +
                     [function(ai, name) for name in [
                         "glassed_ai_absolute", "glassed_ai_living_player_unit", "glassed_ai_tracked_unit",
                         "glassed_ai_boss_index", "glassed_ai_fire", "glassed_ai_boss_dead", "glassed_ai_boss_last", "glassed_ai_boss_feed", "glassed_ai_boss_death",
                         "glassed_ai_deaths", "glassed_ai_boss_tick", "glassed_ai_boss_take", "glassed_ai_write_four",
                         "glassed_ai_read_four", "glassed_ai_write_network_state", "glassed_ai_read_network_state",
                         "glassed_ai_unit_group", "glassed_ai_prize_place", "glassed_ai_prize_mark",
                         "glassed_ai_prize_watch"]])
    if fault:
        code = mutated(code, *fault)
    return (("under_test_header.inc", header), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_ai_fire", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_ai_fire", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_ai_fire with a fault ({control}) passed '{case}': the test cannot see it"


# the fire goes over the units before their deaths are read, on the host, in the Covenant's own tick
def test_the_covenant_tick_asks_the_fire():
    text = function(read("port/linux/game/glassed_ai.c"), "glassed_ai_covenant_tick")
    call = "\t\tif (glassed_ai.placed)\n\t\t{\n\t\t\tglassed_ai_fire();\n\t\t\tglassed_ai_deaths();\n"
    assert text.count(call) == 1 and text.index("if (!network_game_distributed_client())") < text.index(call)


# the players' fire deals its tick's share through the same hit
def test_the_players_fire_shares_the_hit():
    text = function(read("port/linux/game/royale_beam.c"), "royale_beam_damage_tick")
    assert text.count("royale_beam_hit(unit_index, &position, per_tick);") == 1
