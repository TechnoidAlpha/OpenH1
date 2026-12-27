"""The real glassed_ai_* readers (port/linux/game/glassed_ai_rules.c): the AI test's two settings, strict. off keeps the
AI off; none opens the gate and places nothing; an encounter's name is 1 to 31 letters, digits and _, its delay whole seconds 0 to 120
(5 if left out); the kill is whole seconds 1 to 300; a trailing colon, a unit, a sign, a space, an empty or overlong
name and a value out of range are refused, with nothing filled. While the AI is on a player's team is 10 + slot,
for slots 0 to 117 alone. The match's squads of the Covenant: three of those listed, none twice, each as likely, by
the match's seed alone (a fourth past 8 players, a fifth past 12, after the same three), the game's shared random untouched. A bot fights only a living unit no player has on the
Covenant's team, and only with the Covenant on, or a Marine only once the Marines have turned on that bot. The Marines:
their squad always drawn, first, with them on; no enemies of the Covenant until their fight starts, nor of a player
until that player hurts one; a hit between the two sides' AI a share of its damage; the fight started two seconds into
the drop, held (no AI hurts the two groups) until a person on the ground is within the radius and again after a
linger, each side told of the other again after a quiet spell; their test's switch strict. The Covenant's sight test's switch strict; a guard's squad told of
an enemy player on the ground near it in its clear sight, not yet acknowledged, and of no other. The boss: its test's
switch strict; the prize placed only once every unit is dead, once, and never when the fire took the last; a client's
reading of a fall by the fire; the feed's line only for the boss's fall, and
once, and on a client not for a fall already in the first state it takes (a late joiner's); its killer the latest
player's hit just before the death. The drops: a weapon's rounds never past the loot's nor
what it held, a battery at least half used, a type of grenade one at most."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["names", "strict", "bounds", "none", "kill", "kill_bounds", "teams", "team_slots", "off", "squads_draw", "squads_wanted",
         "bot_fight", "squads_forced", "bot_marines", "marines_enemy", "marines_damage", "marines_near", "marines_drop_start",
         "marines_held", "marines_hit_held", "marines_retell", "marines_test", "sight_test", "sight_tell", "sight_in_front", "boxes_out",
         "boss_test", "boss_prize", "prize_marked", "prize_line", "boss_fire_took", "boss_feed", "boss_feed_taken", "boss_killer", "drops", "fire_share"]

# the interface the cases call, and the helpers it calls
FUNCTIONS = ["glassed_ai_test_parse", "glassed_ai_kill_parse", "glassed_ai_player_team", "glassed_ai_squads_wanted", "glassed_ai_squads_draw",
             "glassed_ai_bot_may_fight", "glassed_ai_provoked", "glassed_ai_marines_enemy", "glassed_ai_marines_damage",
             "glassed_ai_marines_near", "glassed_ai_marines_drop_start", "glassed_ai_marines_held",
             "glassed_ai_marines_hit_held", "glassed_ai_marines_retell", "glassed_ai_marines_test_parse",
             "glassed_ai_sight_test_parse", "glassed_ai_sight_tell", "glassed_ai_sight_in_front", "glassed_ai_boxes_out",
             "glassed_ai_boss_test_parse", "glassed_ai_boss_prize_due", "glassed_ai_prize_marked",
             "glassed_ai_prize_line_due", "glassed_ai_boss_fire_took",
             "glassed_ai_boss_feed_due", "glassed_ai_boss_feed_taken",
             "glassed_ai_boss_killer", "glassed_ai_fire_share",
             "glassed_ai_drop_rounds", "glassed_ai_drop_age", "glassed_ai_drop_grenades"]
HELPERS = ["glassed_ai_rules_name_character", "glassed_ai_rules_seconds", "glassed_ai_rules_field",
           "glassed_ai_rules_ai_team"]

# a fault in each rule, the case that must catch it, and the message of the check it must fail at
NEGATIVE_CONTROLS = {
    # a trailing colon read as a delay of 0
    "trailing-colon-zero": (("\t\tif (!glassed_ai_rules_seconds(value + length + 1, GLASSED_AI_TEST_MAXIMUM_DELAY, "
                             "&test.delay_seconds))\n\t\t\treturn FALSE;",
                             "\t\tif (!value[length + 1])\n\t\t\ttest.delay_seconds = 0;\n"
                             "\t\telse if (!glassed_ai_rules_seconds(value + length + 1, GLASSED_AI_TEST_MAXIMUM_DELAY, "
                             "&test.delay_seconds))\n\t\t\treturn FALSE;"), "strict", "a trailing colon refused"),
    # the delay's upper bound removed
    "delay-unbounded": (("GLASSED_AI_TEST_MAXIMUM_DELAY, &test.delay_seconds", "2147483647L, &test.delay_seconds"),
                        "bounds", "121 refused"),
    # none read as an encounter called "none"
    "none-a-name": (("if (value[0] == 'n' && value[1] == 'o' && value[2] == 'n' && value[3] == 'e' && !value[4])",
                     "if (FALSE)"), "none", "none places nothing"),
    # the kill's upper bound of 300 removed
    "kill-unbounded": (("GLASSED_AI_KILL_MAXIMUM, &kill", "2147483647L, &kill"), "kill_bounds", "301 refused"),
    # a free-for-all's own team, the slot, kept: slot 3 the Covenant's ally
    "team-is-slot": (("return GLASSED_AI_PLAYER_TEAM_FIRST + slot;", "return slot;"), "teams",
                     "slot 0 on team 10"),
    # the slots past 117 let through, so a team passes 127
    "slots-unbounded": (("slot >= GLASSED_AI_TEAM_SLOTS", "slot >= 128"), "team_slots", "slot 118 refused"),
    # off read as an encounter called "off"
    "off-a-name": (("if (value[0] == 'o' && value[1] == 'f' && value[2] == 'f' && !value[3])", "if (FALSE)"), "off",
                   "off turns the AI off"),
    # the players past which a match draws more: one too early, and none
    "squads-more-early": (("players > GLASSED_AI_SQUADS_PLAYERS_MORE ?", "players >= GLASSED_AI_SQUADS_PLAYERS_MORE ?"),
                          "squads_wanted", "8 players want 4"),
    "squads-never-more": (("players > GLASSED_AI_SQUADS_PLAYERS_MOST ?", "FALSE ?"), "squads_wanted", "13 players want 4"),
    "squads-fourth-never": (("players > GLASSED_AI_SQUADS_PLAYERS_MORE ?", "FALSE ?"), "squads_wanted", "9 players want 3"),
    # the match's seed not taken: every match draws the same squads
    "squads-unseeded": (("unsigned long squads_seed = seed ^ 0x636F766EUL;", "unsigned long squads_seed = 0x636F766EUL;"),
                        "squads_draw", "every seed draws alike"),
    # drawn from the game's shared random numbers: every later draw of the game's moves
    "squads-shared-random": (("seed_random_range(&squads_seed,", "seed_random_range(get_global_random_seed_address(),"),
                             "squads_draw", "the game's shared random moved"),
    # a squad drawn not taken out (the last open one taken out instead): drawn twice
    "squads-twice": (("open[pick] = open[--open_count];", "--open_count;"), "squads_draw", "twice"),
    # the last open squad never drawn (a range one short)
    "squads-last-never": (("seed_random_range(&squads_seed, 0, open_count)",
                           "seed_random_range(&squads_seed, 0, open_count - 1)"), "squads_draw", "never drawn as"),
    # one more drawn than wanted
    "squads-too-many": (("count < wanted &&", "count <= wanted &&"), "squads_draw", "drew 4 of five"),
    # squads not listed opened: a draw past the file's
    "squads-past-listed": (("open_count < listed && ", ""), "squads_draw", "of five"),
    # the bots' rule loosened, one part at a time
    "bot-covenant-off": (("return covenant && ", "return "), "bot_fight", "fought with the Covenant off"),
    "bot-fights-dead": (("!dead && ", ""), "bot_fight", "a dead unit fought"),
    "bot-fights-players": (("player_index == NONE &&\n", "\n"), "bot_fight", "a player's unit fought"),
    "bot-fights-any-team": (("(team == GLASSED_AI_TEAM_COVENANT || (turned && team == GLASSED_AI_TEAM_MARINES))", "TRUE"),
                            "bot_fight", "a unit of team 13 fought"),
    # (the Marines) a bot fights Marines that have not turned on it
    "bot-fights-marines": (("(turned && team == GLASSED_AI_TEAM_MARINES)", "team == GLASSED_AI_TEAM_MARINES"),
                           "bot_marines", "a Marine fought that had not turned on the bot"),
    # the Marines' squad not forced into the draw
    "marines-squad-not-forced": (("if (forced >= 0 && forced < open_count && wanted > 0)", "if (FALSE)"),
                                 "squads_forced", "not drawn first"),
    # the forced squad left among the others: drawn twice
    "marines-squad-left-open": (("\t\topen[forced] = open[--open_count];\n", ""), "squads_forced", "twice"),
    # the hook's test turned round: a Marine targets every player who has not hurt one
    "marines-hook-turned-round": (("return glassed_ai_provoked(provoked, player_team - GLASSED_AI_PLAYER_TEAM_FIRST) ? TRUE : FALSE;",
                                   "return glassed_ai_provoked(provoked, player_team - GLASSED_AI_PLAYER_TEAM_FIRST) ? FALSE : TRUE;"),
                                  "marines_enemy", "a Marine never targets an unprovoked player"),
    # the Marines and the Covenant enemies from the start (the fight never waits)
    "marines-fight-ungated": (("return fight ? TRUE : FALSE;", "return TRUE;"), "marines_enemy",
                              "the Marines and the Covenant enemies before the fight"),
    # the quarter left out: the AI's hits on each other whole
    "marines-quarter-left-out": (("\t\treturn ai_damage;\n", "\t\treturn 1.0f;\n"), "marines_damage",
                                 "a Marine's hit on the Covenant not a quarter"),
    # a Marine's stray hit on a player it has not turned on hurts
    "marines-stray-hits-hurt": (("\tif (attacker_team == GLASSED_AI_TEAM_MARINES && enemy == FALSE)\n\t\treturn 0.0f;\n", ""),
                                "marines_damage", "a Marine's stray hit on a player it has not turned on did damage"),
    # the share taken by a player's hit too
    "marines-quarter-on-players": (("(attacker_team == GLASSED_AI_TEAM_COVENANT && victim_team == GLASSED_AI_TEAM_MARINES))\n\t{\n\t\treturn ai_damage;",
                                    "(attacker_team == GLASSED_AI_TEAM_COVENANT && victim_team == GLASSED_AI_TEAM_MARINES) ||\n"
                                    "\t\tvictim_team == GLASSED_AI_TEAM_MARINES)\n\t{\n\t\treturn ai_damage;"),
                                   "marines_damage", "a player's hit on the AI scaled"),
    # the fight started by a player not on the ground (riding, falling)
    "marines-start-in-the-air": (("return on_ground && distance >= 0.0f && distance <= radius;",
                                  "return distance >= 0.0f && distance <= radius;"), "marines_near",
                                 "a player not on the ground counted"),
    # a bot taken for a person in a match with people
    "bot-counts-with-people": (("if (!person && any_people)\n\t\treturn FALSE;\n", ""), "marines_near",
                               "a bot counted in a match with people"),
    # the fight never started by the drop, or only once the drop is over
    "drop-start-never": (("return !inserting || phase_ticks >= start_ticks;", "return FALSE;"), "marines_drop_start",
                         "not started after the drop's two seconds"),
    "drop-start-waits-play": (("return !inserting || phase_ticks >= start_ticks;", "return !inserting;"),
                              "marines_drop_start", "not started after the drop's two seconds"),
    # never held, or held for good once somebody left
    "held-never": (("return near_time == NONE || now - near_time > linger_ticks;", "return FALSE;"), "marines_held",
                   "not held with nobody yet"),
    "held-latched-open": (("return near_time == NONE || now - near_time > linger_ticks;", "return near_time == NONE;"),
                          "marines_held", "not held past the linger"),
    # a held side's own hit still hurts it
    "held-own-side": (("return victim_grouped || (", "return (victim_grouped && victim_team != attacker_team) || ("),
                      "marines_hit_held", "an AI's own side hurt"),
    # a held fight holds players' hits too
    "held-players": (("!held || !glassed_ai_rules_ai_team(attacker_team))\n\t\treturn FALSE;",
                      "!held)\n\t\treturn FALSE;"), "marines_hit_held", "a player's hit held"),
    # ... and hits between squads that are not the two groups
    "held-everywhere": (("return victim_grouped || (attacker_team == GLASSED_AI_TEAM_MARINES && "
                         "glassed_ai_rules_ai_team(victim_team));", "return TRUE;"), "marines_hit_held",
                        "another squad's hit held"),
    # a held hit dealt all the same
    "held-unasked": (("\tif (held)\n\t\treturn 0.0f;\n", ""), "marines_damage", "a held hit did damage"),
    # told again with a side all dead, or at once
    "retell-dead": (("return both_alive && quiet_ticks >= limit_ticks;", "return quiet_ticks >= limit_ticks;"),
                    "marines_retell", "told again with a side dead"),
    "retell-always": (("return both_alive && quiet_ticks >= limit_ticks;", "return both_alive;"), "marines_retell",
                      "told again while hits go on"),
    # the test's order unchecked
    "marines-test-order": (("test.watch_second >= test.step_second ||", "FALSE ||"), "marines_test",
                           "a step before the watch taken"),
    # the sight test's slot unbounded: a slot past the players' teams taken
    "sight-test-any-slot": (("!glassed_ai_rules_field(&value, GLASSED_AI_TEAM_SLOTS - 1, &test.slot) || *value++ != ':' ||\n"
                             "\t\t!glassed_ai_rules_field(&value, GLASSED_AI_SIGHT_TEST_MAXIMUM_SECOND",
                             "!glassed_ai_rules_field(&value, 2147483647L, &test.slot) || *value++ != ':' ||\n"
                             "\t\t!glassed_ai_rules_field(&value, GLASSED_AI_SIGHT_TEST_MAXIMUM_SECOND"),
                            "sight_test", "slot 118 taken"),
    # the sight test's open and cover read alike
    "sight-test-cover-open": (("\t\ttest.cover = TRUE;", "\t\ttest.cover = FALSE;"), "sight_test", "cover read as open"),
    # the Covenant's sight through walls: a guard told of a player behind cover
    "sight-through-walls": (("distance <= radius && clear && !acknowledged", "distance <= radius && !acknowledged"),
                            "sight_tell", "a player behind cover told of"),
    # the Covenant's sight unbounded: a player across the island told of
    "sight-unbounded": (("distance >= 0.0f && distance <= radius &&", "distance >= 0.0f &&"), "sight_tell",
                        "a player past the radius told of"),
    # the Covenant's sight taken out: a guard never told of a player in its plain view
    "sight-taken-out": (("return enemy && on_ground && distance >= 0.0f", "return FALSE && enemy && on_ground && distance >= 0.0f"),
                        "sight_tell", "a player in plain view not told of"),
    # the Covenant told of a friend
    # the Covenant's sight behind a guard's back
    "sight-all-round": (("!acknowledged && in_front &&", "!acknowledged &&"), "sight_tell", "a player behind the guard told of"),
    # the Covenant's sight through active camouflage
    "sight-through-camouflage": (("in_front &&\n\t\tcamouflage <= GLASSED_AI_SIGHT_CAMOUFLAGE;", "in_front;"), "sight_tell",
                                 "a camouflaged player told of"),
    # in front all round: a player behind counted as in front
    "in-front-all-round": (("return look_i * to_i + look_j * to_j > 0.0f;", "return TRUE;"), "sight_in_front",
                           "a player square to the side in front"),
    # (the prize out of the boxes) once only: a body pushed into a second box left there
    "boxes-out-once": (("\t\tmoves++;\n\t}\n\treturn NONE;", "\t\treturn (short)(moves + 1);\n\t}\n\treturn NONE;"), "boxes_out",
                       "a body put into a second box not put out of it too"),
    # put out past the far side, through the box
    "boxes-out-far-side": (("case 0: *x = box[0] - 1.0f; break;", "case 0: *x = box[3] + 1.0f; break;"), "boxes_out",
                           "a body by the west side put out at"),
    # the box's height forgotten: a body above it moved
    "boxes-out-no-height": (("*y <= box[4] && z >= box[2] && z <= box[5]", "*y <= box[4]"), "boxes_out",
                            "a body above the box moved"),
    "sight-tells-friends": (("return enemy && on_ground", "return on_ground"), "sight_tell", "a friend told of"),
    # the boss test's second 0 taken: a stand at second -1
    "boss-test-second-zero": ((" || *value ||\n\t\ttest.second < 1)", " || *value)"), "boss_test", "second 0 taken"),
    # the prize placed while one Hunter lives
    "prize-while-one-lives": (("return count > 0 && dead >= count && !placed && !fire;",
                               "return count > 0 && dead > 0 && !placed && !fire;"),
                              "boss_prize", "a prize placed while one Hunter lives"),
    # the prize placed twice
    "prize-twice": (("return count > 0 && dead >= count && !placed && !fire;", "return count > 0 && dead >= count && !fire;"),
                    "boss_prize", "a prize placed twice"),
    # a prize in the burnt ground, for a boss no player ended
    "prize-anyway": (("dead >= count && !placed && !fire;", "dead >= count && !placed;"), "boss_prize",
                     "a prize placed when the fire took the last Hunter"),
    # the mark kept while a unit holds the prize, or after it was taken
    "marked-held": (("return placed && !taken && here && !held;", "return placed && !taken && here;"), "prize_marked",
                    "marked while held"),
    "marked-taken": (("return placed && !taken && here && !held;", "return placed && here && !held;"), "prize_marked",
                     "marked once taken"),
    # the prize's line as it lands, told of one already taken, or told again
    "prize-line-at-once": (("now - first_seen >= GLASSED_AI_PRIZE_LINE_TICKS", "now - first_seen >= 0"), "prize_line",
                           "a line before its second"),
    "prize-line-taken": (("return !told && marked && ", "return !told && "), "prize_line", "a line for a prize not marked"),
    "prize-line-twice": (("return !told && marked && ", "return marked && "), "prize_line", "a line twice"),
    # (a client's) the prize not looked at: a fall off a cliff, which leaves one, told as the fire's
    "fire-prize-unasked": (("return down && killer == NONE && prize == NONE;", "return down && killer == NONE;"),
                           "boss_fire_took", "a fall that left a prize read as the fire's"),
    # (a client's) the killer not looked at
    "fire-killer-unasked": (("return down && killer == NONE && prize == NONE;", "return down && prize == NONE;"),
                            "boss_fire_took", "a player's kill read as the fire's"),
    # a feed line for an ordinary AI kill
    "feed-ordinary-kill": (("return boss && count > 0 && dead >= count && !told;",
                            "return (!boss || (count > 0 && dead >= count)) && !told;"), "boss_feed",
                           "a feed line for an ordinary kill"),
    # the feed's line twice
    "feed-twice": (("return boss && count > 0 && dead >= count && !told;", "return boss && count > 0 && dead >= count;"),
                   "boss_feed", "a feed line twice"),
    # (a client's) a late joiner told of a fall in the first state it takes, as news
    "feed-late-joiner": (("return down && !told && taken;", "return down && !told;"), "boss_feed_taken",
                         "a feed line for a fall in the first state taken"),
    # (a client's) the fall in a later state never told
    "feed-taken-never": (("return down && !told && taken;", "return down && !told && !taken;"), "boss_feed_taken",
                         "no feed line for a fall in a later state"),
    # (a client's) the fall told again from each state
    "feed-taken-twice": (("return down && !told && taken;", "return down && taken;"), "boss_feed_taken",
                         "a feed line twice from the host's state"),
    # the Hunters burnt as fast as the rest
    "boss-burns-plain": (("return boss ? GLASSED_AI_BOSS_FIRE_SHARE : 1.0f;", "return 1.0f;"), "fire_share",
                         "a boss's unit burnt at the plain rate"),
    # everyone burnt as slowly as the Hunters
    "all-burn-slow": (("return boss ? GLASSED_AI_BOSS_FIRE_SHARE : 1.0f;", "return GLASSED_AI_BOSS_FIRE_SHARE;"),
                      "fire_share", "a squad's or a Marine's unit burnt at the boss's share"),
    # a stale hit named the killer (a player who hit long before the fire did it)
    "killer-stale-hit": ((" ||\n\t\t\tdeath_time - time[index] > GLASSED_AI_BOSS_KILLER_TICKS)", ")"), "boss_killer",
                         "a stale hit named the killer"),
    # a drop unrationed: what the guard held kept
    "drop-unrationed": (("\treturn held < loot ? held : loot;", "\treturn held;"), "drops", "a drop over the loot's rounds"),
    # a battery dropped full
    "drop-battery-full": (("return age > GLASSED_AI_DROP_AGE ? age : GLASSED_AI_DROP_AGE;", "return age;"), "drops",
                          "a full battery dropped"),
    # the grenades uncapped
    "grenades-uncapped": (("return held < GLASSED_AI_DROP_GRENADES ? held : GLASSED_AI_DROP_GRENADES;", "return held;"),
                          "drops", "grenades over the loot's"),
}


def generated(fault=None):
    header = read("port/linux/game/glassed_ai_rules.h")
    source = read("port/linux/game/glassed_ai_rules.c")
    code = "\n".join(function(source, name) for name in HELPERS + FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    # (the draw: the game's seeded random, as royale_vehicles.c's draw takes it (test_royale_loot.py checks its constants))
    random = read("source/math/random_math.c")
    random = "\n".join(("enum { RANDOM_A = 1664525L, RANDOM_C = 1013904223L };", function(random, "seed_random"),
                        function(random, "seed_random_range")))
    return (("under_test.inc", header + "\n" + random + "\n" + code),)


def test_every_function_called_by_a_case():
    """each function of the interface is called by the cases (tests/glassed_ai_rules.c), not only compiled"""
    cases = read("tools/harness/tests/glassed_ai_rules.c")
    missing = [name for name in FUNCTIONS if not re.search(r"\b" + name + r"\(", cases)]
    assert not missing, f"not called by any case: {missing}"


def test_every_function_taken():
    """every function glassed_ai_rules.c defines is taken, so a new rule cannot go untested"""
    source = read("port/linux/game/glassed_ai_rules.c")
    defined = set(re.findall(r"^(?:static )?\w[\w *]*?\b(glassed_ai_\w+)\(\s*$", source, re.M))
    assert defined == set(FUNCTIONS + HELPERS), f"defined but not taken, or taken but gone: {defined ^ set(FUNCTIONS + HELPERS)}"


# the host's drop (glassed_ai.c): as many squads as the players in the match want, nobody who only watches among them
DROP_CALLS = {
    "the players are counted": ("glassed_ai_squads_place", "short players = glassed_ai_players();"),
    "and the squads drawn by them": ("glassed_ai_squads_place",
                                     "glassed_ai_squads_draw(royale_match_seed(), glassed->covenant_count, "
                                     "glassed_ai_squads_wanted(players), forced,"),
    "nobody not in the match or watching": ("glassed_ai_players", "count += state != ROYALE_PLAYER_NONE && state != "
                                            "ROYALE_PLAYER_SPECTATING && state != ROYALE_PLAYER_ELIMINATED;"),
}


@pytest.mark.parametrize("what", DROP_CALLS)
def test_the_drop_asks_the_rules(what):
    inside, call = DROP_CALLS[what]
    text = function(read("port/linux/game/glassed_ai.c"), inside)
    assert text.count(call) == 1, f"{what}: {inside} no longer has {call!r} once"


# a client's take of the host's state (glassed_ai.c): the fall's feed line asked of the rule with this machine's
# first state marked, and the mark set once a state is taken
TAKE_CALLS = {
    "the rule asked": ("glassed_ai_boss_take", "boolean news = glassed_ai_boss_feed_taken(glassed_ai.state_boss_down, "
                       "glassed_ai.boss_down,\n\t\t\tglassed_ai.state_boss_taken);"),
    "the line only as news": ("glassed_ai_boss_take", "\t\tif (news)\n\t\t\tglassed_ai_boss_feed("),
    "a state marked taken": ("glassed_ai_boss_take", "\tglassed_ai.state_boss_taken = TRUE;\n}"),
}


@pytest.mark.parametrize("what", TAKE_CALLS)
def test_the_take_asks_the_rules(what):
    inside, call = TAKE_CALLS[what]
    text = function(read("port/linux/game/glassed_ai.c"), inside)
    assert text.count(call) == 1, f"{what}: {inside} no longer has {call!r} once"


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_ai_rules", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    """each fault fails its case at the check its control names, not at another the fault happens to break first"""
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_ai_rules", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_ai_rules with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"glassed_ai_rules with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"
