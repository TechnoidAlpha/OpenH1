"""The words Glassed, Royale and Duel put on the HUD, as their own code draws them (port/linux/game/royale.c,
royale_gulag.c, royale_hud.c, royale_cinema.c, duel.c): Glassed's gulag is the GULAG everywhere, its line promises a
fight only to those who have one coming, its drop says to press jump once a jump does something, a player out is told when their squad-mate can call them back, and solos are told of
players, not squads; Royale keeps every word of its own; Duel's say who won and why; and a line too long for a split
screen's view is drawn smaller, inside it."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run  # noqa: E402

CASES = ["banner", "royale", "gulag", "out", "fitted", "solos", "title", "victory", "report", "duel"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # Royale given Glassed's words
    "royale-gulag": (("royale_glassed() ? L\"GULAG: WIN TO GO BACK   %ld\" :", "1 ? L\"GULAG: WIN TO GO BACK   %ld\" :"),
                     "royale", "\"RECLAIMER: WIN TO REDEPLOY   50\" said 0 times"),
    "royale-wait": (("if (royale_glassed())\n\t\t{\n\t\t\twchar_t time", "if (1)\n\t\t{\n\t\t\twchar_t time"), "royale",
                    "2 lines in Royale's wait"),
    "royale-back": (("royale_glassed() ? L\"BACK FROM THE GULAG  -  DROPPING IN\" :",
                     "1 ? L\"BACK FROM THE GULAG  -  DROPPING IN\" :"), "royale", "\"RECLAIMED  -  REDEPLOYING\" said 0 times"),
    "royale-jump": (("else if (royale_glassed() && royale_insertion_may_jump(player_index))",
                     "else if (royale_insertion_may_jump(player_index))"), "royale", "\"DROP  -  2 SQUADS\" said 0 times"),
    "royale-report": (("royale_glassed() ? L\"GULAG\" : L\"RECLAIMER\"", "L\"GULAG\""), "royale",
                      "\"RECLAIMER\" said 0 times"),
    "royale-solos": (("return royale_glassed() && royale_solos_rule(", "return royale_solos_rule("), "royale",
                     "\"YOUR SQUAD  -  2 SQUADS DROP\" said 0 times"),
    # Glassed left with Royale's
    "gulag-reclaimer": (("royale_glassed() ? L\"GULAG: WAITING FOR AN OPPONENT\" :",
                         "0 ? L\"GULAG: WAITING FOR AN OPPONENT\" :"), "gulag",
                        "\"GULAG: WAITING FOR AN OPPONENT\" said 0 times"),
    "gulag-default-unsaid": (("usnprintf(text, NUMBEROF(text) - 1, L\"IF NO ONE COMES, YOU GO BACK IN %s\", time);",
                              "text[0] = 0;"), "gulag", "YOU GO BACK IN 38\" said 0 times"),
    # the countdown that does not move
    "gulag-countdown-fixed": (("royale_gulag_time_words(alone ? wait :", "royale_gulag_time_words(alone ? 20 :"), "gulag",
                              "YOU GO BACK IN 38\" said 0 times"),
    # a player with nobody to fight behind a fight, promised one
    "gulag-odd-next": (("alone = wait != NONE || fights_before[place] == NONE;",
                        "alone = royale_gulag.queue.fighter[0] == NONE && wait != NONE;"), "gulag",
                       "\"GULAG: WAITING FOR AN OPPONENT\" said 0 times"),
    # the host's word of who waits passed over, and a number made up where it has not said
    "gulag-list-ignored": (("alone = wait != NONE || fights_before[place] == NONE;", "alone = fights_before[place] == NONE;"),
                           "gulag", "the host's word passed over"),
    "gulag-number-unlisted": (("if (royale_glassed() && alone && wait == NONE)\n\t\t\treturn;\n", "\n"), "gulag",
                              "lines before the host has said"),
    "gulag-closed-unsaid": (("color = royale_hud_alarm_color();", "return;"), "gulag", "YOU STILL GO BACK\" said 0 times"),
    "gulag-closed-wrong-promise": (("royale_gulag_draw_closed(FALSE);", "royale_gulag_draw_closed(TRUE);"), "gulag",
                                   "YOU STILL FIGHT\" said 0 times"),
    "gulag-rows-clash": (("royale_gulag_text(royale_glassed() ? 2 : 1, text, &white);", "royale_gulag_text(1, text, &white);"),
                         "gulag", "two lines in one row"),
    "gulag-time-up-unsaid": (("\t\tif (royale_glassed())\n\t\t\troyale_gulag_text(2,", "\t\tif (0)\n\t\t\troyale_gulag_text(2,"),
                             "gulag", "SHIELDS WINS\" said 0 times"),
    "report-reclaimer": (("royale_glassed() ? L\"GULAG\" : L\"RECLAIMER\"", "L\"RECLAIMER\""), "report",
                         "\"GULAG\" said 0 times"),
    # the report's column of a gulag that is off, and Royale's lost with it
    "report-gulag-off": (("gulag_played = !royale_glassed() || royale_gulag_played();", "gulag_played = TRUE;"), "report",
                         "\"GULAG\" said 1 times, not 0"),
    "report-royale-column": (("gulag_played = !royale_glassed() || royale_gulag_played();",
                              "gulag_played = royale_gulag_played();"), "report", "\"RECLAIMER\" said 0 times, not 2"),
    # the jump not said, or said too soon, or faded with the title
    "jump-unsaid": (("else if (royale_glassed() && royale_insertion_may_jump(player_index))", "else if (0)"), "banner",
                    "\"PRESS JUMP TO DROP\" said 0 times"),
    "jump-early": (("else if (royale_glassed() && royale_insertion_may_jump(player_index))", "else if (royale_glassed())"),
                   "banner", "\"DROP  -  2 SQUADS\" said 0 times"),
    "title-jump-unsaid": (("\tif (royale_glassed() && royale_insertion_may_jump(player_index))\n\t{", "\tif (0)\n\t{"), "title",
                          "\"PRESS JUMP TO DROP\" said 0 times"),
    "title-jump-fades": (("ROYALE_PRESS_JUMP_LINE, 1.0f, 0.85f, 0.4f, 1.0f);", "ROYALE_PRESS_JUMP_LINE, 1.0f, 0.85f, 0.4f, fade);"),
                         "title", "\"PRESS JUMP TO DROP\" said 0 times"),
    # a player out told the same whether or not a call is left
    "out-always": (("royale_beacon_may_return(player_index) ?\n", "1 ?\n"), "out", "\"ELIMINATED\" said 0 times"),
    "out-never": (("royale_beacon_may_return(player_index) ?\n", "0 ?\n"), "out", "CALL YOU BACK\" said 0 times"),
    # a long line as wide as it comes, off the middle, or its size left for the next
    "unfitted": (("return width > room && room > 0.0f ? room / width : 1.0f;", "return 1.0f;"), "out", "does not fit a view"),
    "unfitted-banner": (("\tif (justification == 2 && royale_glassed())\n\t{\n\t\troyale_hud_fitted_text(bounds, text, &color);",
                         "\tif (0)\n\t{\n\t\troyale_hud_fitted_text(bounds, text, &color);"), "banner", "does not fit a view"),
    "unfitted-gulag": (("\tif (royale_glassed())\n\t{\n\t\troyale_hud_fitted_text(&bounds, text, color);",
                        "\tif (0)\n\t{\n\t\troyale_hud_fitted_text(&bounds, text, color);"), "gulag", "does not fit a view"),
    "fitted-off": (("rasterizer_text_set_scale(scale, middle, (real)bounds->y0);",
                    "rasterizer_text_set_scale(scale, middle + 60.0f, (real)bounds->y0);"), "fitted", "a long line"),
    "fitted-kept": (("\tif (scale < 1.0f)\n\t\trasterizer_text_set_scale(1.0f, 0.0f, 0.0f);\n", "\n"), "fitted",
                    "the size kept for the next line"),
    # solos with a squad's words, or squads with a player's
    "solos-never": (("return royale_glassed() && royale_solos_rule(", "return 0 && royale_solos_rule("), "solos",
                    "squads of one not solos"),
    "solos-paired": (("\t\tif (taken[squad])\n\t\t\treturn FALSE;\n", "\n"), "solos", "two players in a squad read as solos"),
    "solos-full": (("return rules->phase != ROYALE_RULES_PHASE_LOBBY || joined <= ROYALE_RULES_MAXIMUM_SQUADS;", "return TRUE;"),
                   "solos", "a lobby too full for solos"),
    "solos-twos": (("\tif (squad_size != 1)\n\t\treturn FALSE;\n", "\n"), "solos", "squads of two read as solos"),
    "solos-count": (("for (row = royale_solos() ? 1 : 0; row < 3; row++)", "for (row = 0; row < 3; row++)"), "solos",
                    "the counts: SQUADS 1"),
    "solos-standing": (("royale_solos() ? L\"LAST PLAYER STANDING\" :", "0 ? L\"LAST PLAYER STANDING\" :"), "victory",
                       "\"LAST PLAYER STANDING\" said 0 times"),
    "solos-win": (("cinema_squad_alone(winners) ? L\"%s WINS\" :", "0 ? L\"%s WINS\" :"), "report",
                  "\"SAM WINS\" said 0 times"),
    "solos-totals": (("\t\tif (!solos)\n\t\t{\n\t\t\tusnprintf(text, NUMBEROF(text) - 1, L\"%d\", kills_a + kills_b);",
                      "\t\tif (1)\n\t\t{\n\t\t\tusnprintf(text, NUMBEROF(text) - 1, L\"%d\", kills_a + kills_b);"), "report",
                     "\"0\" said 8 times"),
    # Duel's: two bare numbers, a tie that gives a point unsaid, a long line cut off
    "duel-clock": (("L\"DUEL  ROUND %ld   %ld:%02ld\", rules->round, seconds / 60, seconds % 60",
                    "L\"DUEL  ROUND %ld   %ld\", rules->round, seconds"), "duel", "\"DUEL  ROUND 2   1:00\" said 0 times"),
    "duel-tie": (("if (end->tie)", "if (0)"), "duel", "TAKES THE POINT\" said 0 times"),
    # a round won by a quit said as two numbers, as a kill's is
    "duel-left-unsaid": (("if (end->cause == DUEL_RULES_CAUSE_LEFT)", "if (0)"), "duel",
                         "\"THE OTHER FIGHTER LEFT\" said 0 times"),
    "duel-unfitted": (("\troyale_hud_fitted_text(&bounds, text, color);\n}",
                       "\tdraw_string_set_draw_mode(hud_get_font_index(), NONE, 2, 0, color);\n"
                       "\trasterizer_draw_unicode_string(&bounds, NULL, NULL, 0, text);\n}"), "duel", "does not fit a view"),
}


def without_includes(source):
    """a file's own text"""
    return re.sub(r'^#include [<"].*[>"].*$', "", source, flags=re.M)


def defines(source, names):
    """the #defines whose names match"""
    return "".join(re.findall(rf"^#define {names}[ ].*\n", source, re.M))


def generated(fault=None):
    header = read("port/linux/game/royale.h")
    royale = read("port/linux/game/royale.c")
    hud = read("port/linux/game/royale_hud.c")
    gulag = read("port/linux/game/royale_gulag.c")
    cinema = read("port/linux/game/royale_cinema.c")
    duel = read("port/linux/game/duel.c")
    rules = "\n".join([
        without_includes(read("port/linux/game/royale_rules.h")), without_includes(read("port/linux/game/duel_rules.h")),
        enum_with(header, "ROYALE_PLAYER_NONE = -1"), enum_with(header, "ROYALE_PHASE_NONE = -1"),
        enum_with(header, "ROYALE_RECLAIMER_NONE = 0"), defines(header, r"ROYALE_HUD_ROW\w*"),
        defines(read("port/linux/game/royale_gulag.h"), r"ROYALE_GULAG_\w+_SECONDS"),
        defines(read("port/linux/game/royale_hud.h"), r"ROYALE_(?:PRESS_JUMP_LINE|HUD_GULAG_CLOSED_SECONDS)"),
        defines(hud, r"ROYALE_HUD_(?:BEAM|COUNT|TIMER)\w*"), enum_with(hud, "ROYALE_HUD_NUMBER_LEADING_ZEROS = 1 << 0"),
        "enum { _hud_anchor_bottom_right = 3 };", defines(cinema, r"CINEMA_\w+"), defines(duel, "DUEL_LINE_SIZE")])
    code = "\n".join([
        *(function(royale, name) for name in ("royale_solos_rule", "royale_solos")),
        *(function(hud, name) for name in ("royale_hud_text_fit", "royale_hud_fitted_text", "royale_hud_text",
                                           "royale_hud_draw_counts", "royale_hud_draw_state")),
        *(function(royale, name) for name in ("royale_format_score_name", "royale_winners_label", "royale_text",
                                              "royale_line_height", "royale_window", "royale_hud_row", "royale_door_text",
                                              "royale_draw_banner")),
        *(function(gulag, name) for name in ("royale_gulag_name", "royale_gulag_text", "royale_gulag_fight_seconds",
                                             "royale_gulag_time_words", "royale_gulag_draw_closed", "royale_gulag_draw")),
        "static struct royale_map_config const b30 = { \"b30\" };",
        "static struct { struct royale_map_config const *config; } cinema = { &b30 };",
        function(cinema, "cinema_phase_seconds"), function(cinema, "cinema_smooth"),
        cinema[cinema.index("static long cinema_font("):cinema.index("/* ---------- public code */")],
        *(function(duel, name) for name in ("duel_name", "duel_text", "duel_ordinal", "duel_lines", "duel_draw"))])
    return ("rules.inc", rules), ("generated.inc", mutated(code, *fault) if fault else code)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_words", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_words", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_words with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, \
        f"glassed_words with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
