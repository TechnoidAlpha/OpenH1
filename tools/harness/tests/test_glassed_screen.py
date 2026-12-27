"""Glassed's screen, its data (port/linux/game/glassed_screen.c): the map's world-to-map transform and each marker's rule
(you, the squad but you, the fire's ring in its three cases, the beacons, the gulag, the pods, the Hunters while they
live), the supply pods' call-out (the fall's line on the tick the loot's crate starts to fall, royale_loot.c's
royale_loot_pod_fall_start, on a host's clock and a client's, ENDGAME's drop with one warning for all its pods), who is told, the eight
ways, the squad's tags (squads of two: Royale's one squadmate, royale_rules.c's royale_rules_squadmate), and pings in a
game without teams (network_markers.c's markers_available and markers_sees: a Glassed game's squads, never Royale's; and
markers_host_send: which machines have a ping, a mate's who may yet come back too)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["map", "fire", "pod-state", "model", "squadmate-had", "callout-host", "callout-client", "callout-late", "callout-early",
         "pod-falls", "arrow",
         "prize", "call-once", "call-broken", "call-tapped", "call-moved", "call-late", "call-stale", "call-two",
         "call-told", "told", "words", "way", "tags", "squad-others", "squad-shown", "squadmate", "enemy", "pings-gate",
         "pings-host", "pings-sees", "pings-late", "pings-sent"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # a marker off by one unit (the map's x a unit east)
    "marker-off-by-one": (("*u = (x - land_minimum[0]) / width;", "*u = (x + 1.0f - land_minimum[0]) / width;"),
                          "map", "the north-west corner"),
    # the fire's reach a unit out
    "reach-off-by-one": (("*radius = MAX(-margin, 0.0f);", "*radius = MAX(-margin + 1.0f, 0.0f);"), "fire",
                         "the ring's reach"),
    # the viewer drawn as one of their own squad
    "viewer-in-squad": (("if (input->squad_slot[index] == input->viewer_slot || !input->squad_living[index])",
                         "if (!input->squad_living[index])"), "model", "the viewer drawn as their own squad member"),
    # a dead Hunter still drawn
    "dead-hunter": (("if (input->hunter_living[index])", "if (1)"), "model", "a dead Hunter drawn"),
    # a call's line never latched, or told as it starts, or with no gap; a tone every tick, or by the call
    "call-never-latched": (("line_done = before.held[other].line_done;", "line_done = FALSE;"), "call-once",
                           "a line for a call already passed over"),
    "tone-every-tick": (("now - calls->beacon_tone[beacon] >= GLASSED_SCREEN_CALL_PULSE_TICKS", "TRUE"), "call-once",
                        "a tone at tick"),
    "tone-by-call": (("calls->beacon_tone[beacon] == NONE || ", "TRUE || "), "call-two", "lines and"),
    "line-at-once": (("now - call->start >= GLASSED_SCREEN_CALL_LINE_TICKS", "now >= call->start"), "call-tapped",
                     "lines for taps"),
    "line-no-gap": (("now - calls->squad_line[call->squad] >= GLASSED_SCREEN_CALL_AGAIN_TICKS", "TRUE"), "call-tapped",
                    "lines for two calls ten seconds apart"),
    # tones going on after a call broke
    "tone-after-break": (("\tcalls->count = 0;\n\tfor", "\tif (!count && calls->count)\n\t{\n\t\tdue->tone_beacon["
                          "due->tone_count++] = 1;\n\t}\n\tcalls->count = 0;\n\tfor"), "call-broken",
                         "after the call broke"),
    # a call known by its place in the list
    "call-by-place": (("if (before.held[other].slot == call->slot && before.held[other].start == call->start)",
                       "if (other == index)"), "call-moved", "after the second moved up"),
    "late-joiner-told": (("first = !calls->seen;", "first = FALSE;"), "call-late", "a late joiner told"),
    "stale-tone": (("!quiet && !stale && ", "!quiet && "), "call-stale", "the last tone"),
    "told-own-squad": ((" && viewer_squad != caller_squad;", ";"), "call-told", "the caller's own squad told"),
    "told-gulag": (("return glassed_screen_pod_told(viewer_state) && viewer_squad != caller_squad;",
                    "return viewer_squad != caller_squad;"), "call-told", "told 1"),
    # the prize lying, never marked
    "prize-unmarked": (("\tif (input->have_prize)\n", "\tif (0)\n"), "prize", "0 prizes"),
    # the gulag never shown closed
    "gulag-open": (("if (model->count > before && input->gulag_closed)", "if (0)"), "model", "the gulag"),
    # a gulag drawn where there is none, and the map's key not told whether there is
    "gulag-always": (("\tif (input->have_gulag)\n", "\tif (1)\n"), "model", "a gulag drawn in a match with none"),
    "gulag-untold": (("model->have_gulag = input->have_gulag;", ";"), "model", "says it has none"),
    # the beacons drawn for a player with no one to call back
    "beacons-alone": (("if (!input->have_squadmate && !input->beacon_called[index])", "if (0)"), "model",
                      "2 beacons drawn for a viewer with no squad-mate"),
    # ... or a called beacon hidden from them too
    "called-hidden": (("if (!input->have_squadmate && !input->beacon_called[index])", "if (!input->have_squadmate)"),
                      "model", "0 beacons drawn for a viewer with no squad-mate"),
    # ... hidden from everyone before the squads are drawn, or shown to solos then
    "lobby-no-beacons": (("return drawn ? mate : !solos;", "return mate;"), "squadmate-had",
                         "no beacons before the squads of two are drawn"),
    "lobby-solos": (("return drawn ? mate : !solos;", "return !drawn || mate;"), "squadmate-had",
                    "beacons for solos before the drop"),
    # the seconds to a fall rounded down (0.1 s to go is 0)
    "seconds-down": (("*seconds = (short)MIN((fall_start - now + ticks_per_second - 1) / MAX(ticks_per_second, 1), 32767);",
                      "*seconds = (short)MIN((fall_start - now) / MAX(ticks_per_second, 1), 32767);"),
                     "pod-state", "a tick out"),
    # the call-out a tick early
    "callout-early": (("if (now >= fall_start)\n", "if (now >= fall_start - 1)\n"), "callout-host",
                      "the fall's line at tick"),
    # ENDGAME ignored: the fall's line at the planned time, not the crate's
    "callout-endgame-ignored": (("if (now >= fall_start)\n", "if (now >= planned)\n"), "callout-client",
                                "the fall's line at tick"),
    # the fall's line never latched: it comes again every tick after the fall
    "called-never-latched": (("if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL)\n\t\t\tcallout->called[index] = TRUE;",
                              "if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL)\n\t\t\t;"), "callout-host",
                             "fall lines"),
    # the warning never latched: it comes again every tick to the fall
    "warned-never-latched": (("if (lines[index] != GLASSED_SCREEN_POD_LINE_NONE)\n\t\t\tcallout->warned[index] = TRUE;",
                              "if (lines[index] != GLASSED_SCREEN_POD_LINE_NONE)\n\t\t\t;"), "callout-host",
                             "warnings"),
    # the first tick's guard set in LOBBY (a late joiner told of pods long landed)
    "guard-in-lobby": (("callout->seen = callout->seen || playing;", "callout->seen = TRUE;"), "callout-late",
                       "a late joiner told of a pod landed"),
    # the guard passing over a pod that has only begun to fall (a late ENDGAME's lines lost)
    "guard-fallen": (("now >= fall_start[index] + fall_ticks)", "now > fall_start[index])"), "callout-late",
                     "ENDGAME at PLAY's start, seen a tick late"),
    # pods sent early: no warning, one on every fall, or none for a pod past the first
    "early-unwarned": (("if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL && !warned[index])", "if (0)"), "callout-early",
                       "no warning for pods sent early"),
    "early-always": (("if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL && !warned[index])",
                      "if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL)"), "callout-early", "warned of again"),
    "early-first-only": (("if (lines[index] == GLASSED_SCREEN_POD_LINE_FALL && !warned[index])",
                          "if (index == 0 && lines[index] == GLASSED_SCREEN_POD_LINE_FALL && !warned[index])"), "callout-early",
                         "the pods left"),
    # ENDGAME's start taken as the tick now, not from the phase's ticks
    "endgame-start-now": (("phase == ROYALE_PHASE_ENDGAME ? now - phase_time : NONE",
                           "phase == ROYALE_PHASE_ENDGAME ? now : NONE"), "pod-falls", "the fall's start in ENDGAME"),
    # every pod's fall read from the first pod's drop
    "falls-first-drop": (("royale_seconds_to_ticks((real)plan->pods[index].drop_second)",
                          "royale_seconds_to_ticks((real)plan->pods[0].drop_second)"), "pod-falls",
                         "pod 1's fall in PLAY"),
    # OVERHEAD from the rounded metres (under 4.5 m, not 5)
    "overhead-rounded": (("return metres < GLASSED_SCREEN_POD_OVERHEAD_METRES ? 2 : 1;",
                          "return (short)(metres + 0.5f) < GLASSED_SCREEN_POD_OVERHEAD_METRES ? 2 : 1;"), "words",
                         "4.7 m not overhead"),
    # the call-out shown to a gulag fighter
    "callout-gulag": (("return state == ROYALE_PLAYER_ALIVE ||",
                       "return state == ROYALE_PLAYER_GULAG || state == ROYALE_PLAYER_ALIVE ||"),
                      "told", "a gulag fighter told"),
    # a tag drawn for the viewer themself
    "tag-viewer": (("if (members[index] == NONE || members[index] == viewer_slot)", "if (members[index] == NONE)"),
                   "tags", "slot"),
    # the HUD's tags from a viewer it does not know: the viewer tagged
    "others-viewer": (("found = glassed_screen_tag_slots(glassed_screen_slot(viewer_player_index),",
                       "found = glassed_screen_tag_slots(NONE,"), "squad-others", "a squad of two"),
    # an empty seat ends the squad: the seats after it hidden
    "squad-hole": (("\t\tif (member == NONE)\n\t\t\tcontinue;\n\t\tmembers[count++] = member;",
                    "\t\tif (member == NONE)\n\t\t\tbreak;\n\t\tmembers[count++] = member;"), "squad-others",
                   "a squad of four with a hole at seat 1"),
    # any squad's player taken for a squadmate
    "squadmate-any-squad": (("return player_index != NONE && squad != NONE && royale_squad_of(player_index) == squad;",
                             "return player_index != NONE && squad != NONE;"), "squadmate",
                            "another squad's unit taken for a squadmate's"),
    # a vehicle's driver read, never its gunner
    "squadmate-driver-only": (("unit_index = unit->unit.gunner_object_index != NONE ? unit->unit.gunner_object_index : "
                               "unit->unit.driver_object_index;", "unit_index = unit->unit.driver_object_index;"),
                              "squadmate", "a vehicle a squadmate guns"),
    # a squadmate's unit an enemy to a ping
    "enemy-mate": (("if (enemy && glassed_screen_ping_squadmate(markers_player_index(viewer), object_index))",
                    "if (0)"), "enemy", "a squadmate on foot an enemy"),
    # a squadmate riding an enemy player to a ping
    "enemy-mate-riding": ((" &&\n\t\t\t!glassed_screen_ping_squadmate(markers_player_index(viewer), rider_index))",
                           ")"), "enemy", "a squadmate riding taken for an enemy player"),
    # a Glassed gulag fighter's pings let through
    "ping-gulag-refused": (("return !glassed_screen_in_fight(state);",
                            "return !glassed_screen_in_fight(state) && state != ROYALE_PLAYER_GULAG;"), "pings-gate",
                           "a Glassed gulag fighter's D-pad taken for pings"),
    # the D-pad taken for pings whoever the player is
    "pad-open-anyone": ((" &&\n\t\t!glassed_screen_ping_refused(local_player_get_player_index("
                         "controller_remap_local_player(port)));", ";"), "pings-gate",
                        "a Glassed gulag fighter's D-pad taken for pings"),
    # Glassed's refusal in every game
    "refused-everywhere": (("if (!glassed_screen_on() || player_index == NONE)\n\t\treturn FALSE;\n\tstate =",
                            "if (player_index == NONE)\n\t\treturn FALSE;\n\tstate ="), "pings-gate",
                           "a team game's player refused by Glassed's rule"),
    # a ping seen by another squad
    "ping-other-squad": (("if (pinger_squad == NONE || viewer_squad == NONE || pinger_squad != viewer_squad)",
                          "if (pinger_squad == NONE || viewer_squad == NONE)"), "pings-sees",
                         "another squad sees the ping"),
    # a gulag fighter sees their squad's pings
    "ping-gulag": (("return glassed_screen_in_fight(viewer_state);", "return TRUE;"), "pings-sees", "a gulag fighter"),
    # a late joiner in a leaver's slot (out) sees the squad's pings
    "ping-late-joiner": (("return glassed_screen_in_fight(viewer_state);",
                          "return viewer_state != ROYALE_PLAYER_GULAG;"), "pings-late",
                         "a late joiner in a leaver's slot (out) sees"),
    # a ping sent to those who see it as it comes, and never again (a mate called back has none of it)
    "sent-once": (("markers_sent_to(pinger, player);", "markers_sees(pinger, player);"), "pings-sent",
                  "a ping not sent to a mate watching"),
    # ... to every squad, to one out for good, to none in the gulag
    "sent-any-squad": (("return pinger_squad != NONE && pinger_squad == viewer_squad &&\n", "return pinger_squad != NONE &&\n"),
                       "pings-sent", "a ping sent to 5 machines"),
    "sent-out": (("(glassed_screen_squad_shown(viewer_state) || viewer_state == ROYALE_PLAYER_GULAG);", "TRUE;"), "pings-sent",
                 "a ping sent to a mate out (a late joiner in a leaver's slot)"),
    "sent-no-gulag": (("(glassed_screen_squad_shown(viewer_state) || viewer_state == ROYALE_PLAYER_GULAG);",
                       "glassed_screen_squad_shown(viewer_state);"), "pings-sent", "a ping not sent to a mate in the gulag"),
    # ... in Royale, and across the teams of a game that has them
    "sent-in-royale": (("\tif (!glassed_screen_on() || pinger_player_index == NONE || viewer_player_index == NONE)\n"
                        "\t\treturn FALSE;\n\treturn glassed_screen_ping_kept(",
                        "\treturn glassed_screen_ping_kept("), "pings-sent", "a ping sent to a Royale squad-mate"),
    "sent-in-teams": (("(!game_engine_has_teams() &&\n\t\tglassed_screen_ping_sent(", "(TRUE &&\n\t\tglassed_screen_ping_sent("),
                      "pings-sent", "a team game's ping sent by Glassed's squads"),
    # an out pinger's ping still shown to the squad
    "ping-pinger-out": (("\tif (!glassed_screen_in_fight(pinger_state))\n\t\treturn FALSE;\n", ""), "pings-late",
                        "an out pinger's ping seen"),
    # a player not in the game left free to ping (the refusal's old list)
    "refused-not-none": (("return !glassed_screen_in_fight(state);",
                          "return state == ROYALE_PLAYER_GULAG || state == ROYALE_PLAYER_SPECTATING || "
                          "state == ROYALE_PLAYER_ELIMINATED;"), "pings-gate",
                         "a Glassed player not in the game's D-pad taken for pings"),
    # the host's own check dropped: a changed build's ping from one out taken
    "host-no-refusal": (("\tif (glassed_screen_ping_refused(player_index))\n"
                         "\t\treturn \"not playing on the island\";\n", ""),
                        "pings-host", "the host takes a Glassed gulag fighter's ping"),
    # the squad's tags for a viewer out (a late joiner in a leaver's slot)
    "tags-for-out": (("|| viewer_state == ROYALE_PLAYER_SPECTATING;",
                      "|| viewer_state == ROYALE_PLAYER_SPECTATING || viewer_state == ROYALE_PLAYER_ELIMINATED;"),
                     "squad-shown", "a viewer out (a late joiner in a leaver's slot) shown the squad's tags"),
    # a dead mate watching loses the squad's tags
    "tags-no-watcher": ((" || viewer_state == ROYALE_PLAYER_SPECTATING;", ";"), "squad-shown",
                        "a viewer watching not shown the squad's tags"),
    # the HUD's list of the squad made for any viewer
    "tags-rule-skipped": (("if (squad == NONE || !glassed_screen_squad_shown((short)royale_player_state("
                           "viewer_player_index)))", "if (squad == NONE)"), "squad-shown",
                          "a viewer in the gulag shown the squad's tags"),
    # a downed mate taken for one out of the fight
    "in-fight-no-downed": ((" ||\n\t\tstate == ROYALE_PLAYER_DOWNED;", ";"), "pings-late", "a downed mate"),
    # a ping let through in Royale
    "ping-royale": (("return royale_active() && royale_glassed();", "return royale_active();"), "pings-gate",
                    "pings let through in Royale"),
}


def defines(header):
    """the header's GLASSED_SCREEN_ #defines (one over two lines too)"""
    return "".join(re.findall(r"^#define GLASSED_SCREEN_\w+(?:[^\n]*\\\n)*[^\n]*\n", header, re.M))


def generated(fault=None):
    screen = read("port/linux/game/glassed_screen.c")
    header = read("port/linux/game/glassed_screen.h")
    royale = read("port/linux/game/royale.h")
    loot = read("port/linux/game/royale_loot.c")
    rules = read("port/linux/game/royale_rules.c")
    rules_header = read("port/linux/game/royale_rules.h")
    markers = read("port/linux/game/network_markers.c")
    code = "\n\n".join([
        defines(header),
        f"#define ROYALE_RULES_MAXIMUM_SLOTS {constant(rules_header, 'ROYALE_RULES_MAXIMUM_SLOTS')}",
        "#define SLOT_NONE 0xFF",
        "struct royale_rules { struct { byte squad; } slots[ROYALE_RULES_MAXIMUM_SLOTS]; };",
        enum_with(royale, "ROYALE_PLAYER_NONE = -1"), enum_with(royale, "ROYALE_PHASE_NONE = -1"),
        enum_with(header, "GLASSED_SCREEN_MARKER_YOU = 0"), enum_with(header, "GLASSED_SCREEN_BEACON_TAKEN_BIT = 0"),
        enum_with(header, "GLASSED_SCREEN_POD_WAITING = 0"), enum_with(header, "GLASSED_SCREEN_FIRE_NONE = 0"),
        enum_with(header, "GLASSED_SCREEN_POD_LINE_NONE = 0"),
        structure(header, "glassed_screen_marker"), structure(header, "glassed_screen_model"),
        structure(header, "glassed_screen_input"), structure(header, "glassed_screen_callout"),
        function(loot, "royale_loot_pod_fall_start"),
        function(rules, "royale_rules_valid_slot"), function(rules, "royale_rules_squadmate"),
        function(screen, "glassed_screen_map_point"), function(screen, "glassed_screen_fire"),
        function(screen, "glassed_screen_pod_state"), function(screen, "glassed_screen_add"),
        function(screen, "glassed_screen_has_squadmate"),
        function(screen, "glassed_screen_model_make"), function(screen, "glassed_screen_pod_line"),
        function(screen, "glassed_screen_pods_unwarned"),
        function(screen, "glassed_screen_pod_arrow"), function(screen, "glassed_screen_pod_told"),
        function(screen, "glassed_screen_pod_word"), function(screen, "glassed_screen_way"),
        structure(header, "glassed_screen_call"), structure(header, "glassed_screen_calls"),
        structure(header, "glassed_screen_call_due"), function(screen, "glassed_screen_calls_reset"),
        function(screen, "glassed_screen_call_step"), function(screen, "glassed_screen_call_told"),
        function(screen, "glassed_screen_tag_slots"),
        function(screen, "glassed_screen_in_fight"), function(screen, "glassed_screen_squad_shown"),
        function(screen, "glassed_screen_ping_seen"), function(screen, "glassed_screen_ping_kept"),
        function(screen, "glassed_screen_on"),
        function(screen, "glassed_screen_slot"), function(screen, "glassed_screen_pings"),
        function(screen, "glassed_screen_ping_sees"), function(screen, "glassed_screen_ping_sent"),
        function(screen, "glassed_screen_ping_refused"),
        function(screen, "glassed_screen_pod_fall"), function(screen, "glassed_screen_callout_step"),
        function(screen, "glassed_screen_pod_falls"), function(screen, "glassed_screen_squad_members"),
        function(screen, "glassed_screen_squad_others"),
        function(screen, "glassed_screen_ping_squadmate"),
        function(markers, "markers_available"), function(markers, "network_markers_pad_open"),
        enum_with(markers, "_marker_kind_point,"),
        re.search(r"^#define MARKER_WORLD_LIMIT .*$", markers, re.M).group(0),
        function(markers, "network_markers_point_valid"), function(markers, "markers_network_game"),
        function(markers, "markers_host_refusal"),
        function(markers, "markers_player_index"),
        function(markers, "markers_sees"), structure(markers, "marker_message"), structure(markers, "marker_wire"),
        function(markers, "markers_sent_to"), function(markers, "markers_host_send"), function(markers, "markers_unit_team"),
        function(markers, "markers_object_enemy")])
    # (the harness reads the sources with CRLF as LF)
    if fault:
        code = mutated(code, *fault)
    return (("generated.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_screen", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_screen", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_screen with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"glassed_screen with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"


def test_royale_unchanged_by_the_gate():
    """the pings' gate and the squad's tags are Glassed's alone: network_markers.c asks glassed_screen_pings, and the
    HUD's Royale path still tags royale_squadmate_of's one mate"""
    markers = read("port/linux/game/network_markers.c")
    hud = read("port/linux/game/royale_hud.c")
    assert "!game_engine_has_teams() && !glassed_screen_pings()" in markers
    assert "royale_hud_draw_mate(local_player_index, player_index, royale_squadmate_of(player_index));" in hud


def test_the_game_asks_the_rules():
    """the map's model asks who is shown the squad before it lists them, and the host asks for its refusal, and stops
    on one, before anything else"""
    screen = read("port/linux/game/glassed_screen.c")
    markers = read("port/linux/game/network_markers.c")
    assert screen.count("glassed_screen_squad_shown((short)royale_player_state(viewer)) ?\n"
        "\t\tglassed_screen_squad_members(squad, members) : 0;") == 1
    assert markers.count("\trefusal = markers_host_refusal(player_index, pinger, kind, point);\n"
        "\tif (refusal)\n\t{\n\t\tmarkers_refused(player_index, refusal);\n\t\treturn;\n\t}\n") == 1
