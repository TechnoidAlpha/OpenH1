"""Glassed's map screen as it is drawn (port/linux/game/glassed_map_screen.c, all but its letters', sprites' and quads' own
drawing): its words over the whole match's clock, b30's own stages under the real fire (royale_beam.c), for players all over
the island and off it; the key, the markers and their words, the arrow to the beam, the lines before the island is made, what
holding action would do (royale_hud.c's words), and when it is said to be up; and that the way to safe ground, said here and
pointed to by the HUD (royale_hud.c's), leads to land the next surge leaves."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["clock", "walk", "steady", "run", "hud-arrow", "watching", "key", "key-parts", "gulag-off", "beam",
         "markers", "beacon-beat", "prize", "hunters", "no-island", "action", "downed",
         "action-words", "up", "log"]

# (the nearest land asked for, and left as it is when there is none to give)
OLD_WAY = "\t\t\treturn TRUE;\n\t\tnearest = glassed_map_apart("

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # (the words) the island's end, and the last surge, not known for what they are
    "end-unsaid": (("\tif (everything)\n\t\treturn _glassed_map_safety_glassed;\n", "\n"), "clock", "all glassed, and said"),
    "nowhere-unsaid": (("\tif (target >= GLASSED_MAP_LAST_TARGET)\n\t\treturn _glassed_map_safety_nowhere;\n", "\n"), "clock",
                       "the last surge takes it all"),
    "nowhere-early": (("#define GLASSED_MAP_LAST_TARGET 0.9999f", "#define GLASSED_MAP_LAST_TARGET 0.8f"), "clock", "no safe ground said to be left"),
    # the next surge not looked at: safe until the fire comes
    "target-unasked": (("return depth > 0.0f || target_depth > 0.0f ?", "return depth > 0.0f ?"), "clock",
                       "no way to safe ground"),
    # straight away from the beam, whatever is there (as it was)
    "straight-away": ((OLD_WAY, "\t\t\treturn TRUE;\n\t\tif (1)\n\t\t\treturn TRUE;\n\t\tnearest = glassed_map_apart("), "walk", "no safe ground after"),
    "straight-away-said": ((OLD_WAY, "\t\t\treturn TRUE;\n\t\tif (1)\n\t\t\treturn TRUE;\n\t\tnearest = glassed_map_apart("), "clock", "farther out"),
    "straight-away-hud": ((OLD_WAY, "\t\t\treturn TRUE;\n\t\tif (1)\n\t\t\treturn TRUE;\n\t\tnearest = glassed_map_apart("), "hud-arrow", "which burns"),
    "way-back": (("beam->safe.i = (place->x - point->x) / away;", "beam->safe.i = (point->x - place->x) / away;"), "clock",
                 "sent farther out"),
    # safe from the fire as it is, not from the surge to come
    "refuge-now": (("royale_beam_refuge(TRUE, GLASSED_MAP_SAFE_MARGIN,", "royale_beam_refuge(FALSE, GLASSED_MAP_SAFE_MARGIN,"),
                   "walk", "no safe ground after"),
    # the way turned back and forth, or left behind by one who runs along the fire, or never looked for again, or every frame
    "refuge-flips": (("nearest * GLASSED_MAP_REFUGE_NEARER + GLASSED_MAP_REFUGE_NEARER_BY", "nearest"), "steady", "the way changed"),
    "refuge-slides-far": (("#define GLASSED_MAP_REFUGE_ALONG 0.05f", "#define GLASSED_MAP_REFUGE_ALONG 1.0f"), "steady",
                          "the way changed"),
    "refuge-behind": (("nearest * GLASSED_MAP_REFUGE_ALONG + GLASSED_MAP_REFUGE_ALONG_BY", "-1.0f"), "run", "left behind by"),
    "refuge-kept": (("#define GLASSED_MAP_REFUGE_STEP 0.5f", "#define GLASSED_MAP_REFUGE_STEP 1000.0f"), "run", "left behind by"),
    "refuge-gap": (("#define GLASSED_MAP_REFUGE_AFRESH 1.5f", "#define GLASSED_MAP_REFUGE_AFRESH 1000.0f"), "run", "looked again"),
    "refuge-often": (("#define GLASSED_MAP_REFUGE_STEP 0.5f", "#define GLASSED_MAP_REFUGE_STEP 0.01f"), "run", "times in 90 frames"),
    "refuge-old-surge": (("glassed_map_refuges[local_player_index].target == target &&", "1 &&"), "steady",
                         "where the last surge left safe"),
    "refuge-always": (("#define GLASSED_MAP_REFUGE_STEP 0.5f", "#define GLASSED_MAP_REFUGE_STEP 0.0f"), "steady", "looked for 120 times"),
    "refuge-after": (("\tmemset(glassed_map_refuges, 0, sizeof(glassed_map_refuges));\n", "\n"), "steady", "kept after the match"),
    "refuge-shared": (("glassed_map_safe_way(view->local_player_index,", "glassed_map_safe_way(0,"), "steady",
                      "told the first one's"),
    # the HUD's arrow its own way, its metres another's, up with none left, and Royale's changed
    "hud-own-way": (("\tif (warning && royale_glassed())\n", "\tif (0)\n"), "hud-arrow", "which burns"),
    "hud-none-left": (("\tif (target >= GLASSED_MAP_LAST_TARGET)\n\t\treturn FALSE;\n", "\n"), "hud-arrow",
                      "an arrow with no safe ground left"),
    "hud-move": (("ground ? L\"WARNING: GLASSING BEAM  -  MOVE\" : L\"WARNING: GLASSING BEAM\"", "L\"WARNING: GLASSING BEAM  -  MOVE\""),
                 "hud-arrow", "told to move, with no safe ground left"),
    "hud-metres": (("\tbeam->away = away - GLASSED_MAP_SAFE_MARGIN;\n", "\n"), "hud-arrow", "which burns"),
    "hud-units": (("(short)PIN(away * 3.048f,", "(short)PIN(away,"), "hud-arrow", "m to ground"),
    "hud-royale": (("\tif (warning && royale_glassed())\n", "\tif (warning)\n"), "hud-arrow", "Royale's arrow moved"),
    # the ways turned about
    "ways-turned": (("L\"east\", L\"north-east\", L\"north\", L\"north-west\"", "L\"east\", L\"north-west\", L\"north\", L\"north-east\""),
                    "clock", "sent farther out"),
    # the island's end kept from one watching
    "end-watching": (("\tif (safety == _glassed_map_safety_glassed)\n", "\tif (safety == _glassed_map_safety_glassed && on_island)\n"),
                     "watching", "the island's end not said"),
    "watching-told": (("boolean on_island = unit_index != NONE && (state == ROYALE_PLAYER_ALIVE || state == "
                       "ROYALE_PLAYER_DOWNED);", "boolean on_island = TRUE;"), "watching", "told one watching"),
    # (the words) the old ones: a press that does not say to hold, ground said to be safe whatever comes
    "scores-no-hold": (("L\"TAP, THEN HOLD FOR SCORES\"", "L\"DOUBLE TAP FOR SCORES\""), "action", "how to have the scores"),
    "safe-for-good": (("L\"You are safe from the next surge.\"", "L\"You are on safe ground.\""), "clock", "safe: "),
    "gulag-way-in": (("L\"GULAG\" }", "L\"THE WAY IN\" }"), "key", "no GULAG in the key"),
    # (the key) a row's picture another's, the next surge's line whole
    "key-swapped": (("{ GLASSED_SCREEN_MARKER_POD, L\"SUPPLY POD\" }", "{ GLASSED_SCREEN_MARKER_HUNTERS, L\"SUPPLY POD\" }"), "key",
                    "beside SUPPLY POD"),
    "key-whole": (("glassed_map_line(view, x, middle, x + 7.0f * scale, middle, glassed_map_color(view, GLASSED_MAP_NEXT, 1.0f));",
                   ";"), "key", "NEXT SURGE in 1 pieces"),
    # (GULAG off) the key's row of it kept, or its place left empty; the map's words of it, and the HUD's
    "gulag-off-key": (("return model->have_gulag;", "return TRUE;"), "gulag-off", "GULAG off in the key 1 times"),
    "gulag-off-gap": (("\t\tif (!glassed_map_key_has(model, rows[index].kind))\n\t\t\tcontinue;\n",
                       "\t\tif (!glassed_map_key_has(model, rows[index].kind))\n\t\t{\n\t\t\ty += tall;\n\t\t\tcontinue;\n\t\t}\n"),
                      "gulag-off", "SUPPLY POD 0.0 higher"),
    "gulag-off-said": (("\tif (model->have_gulag)\n", "\tif (1)\n"), "gulag-off", "the map's words of a gulag off"),
    "gulag-off-hud": (("closed = royale_gulag_played() && beam.", "closed = beam."), "gulag-off",
                      "the HUD says 1 times that a gulag off"),
    # (the key) a squad-mate and the beacons for one who has none, and the Hunters with no Covenant
    "key-alone": (("return model->have_squadmate;", "return TRUE;"), "key-parts", "SQUAD-MATE in the key 1 times"),
    "called-beacon-unkeyed": (("return model->have_squadmate || index < model->count;", "return model->have_squadmate;"),
                              "key-parts", "a called beacon in the key"),
    "key-covenant": (("return model->have_hunters;", "return TRUE;"), "key-parts", "HUNTERS in the key 1 times"),
    # (the beam's arrow) pointing back, or left in the middle
    "beam-back": (("*turn = glassed_map_turn(dx, dy);", "*turn = glassed_map_turn(-dx, -dy);"), "beam", "the arrow points"),
    "beam-middle": (("\t*arrow_x = middle_x + dx * part;", "\t*arrow_x = middle_x;\n\tpart = 0.0f;"), "beam",
                    "in from the map's edge"),
    # (the markers) a taken beacon as a lit one, the closed gulag not crossed, the pods' words
    "beacon-taken": (("if (TEST_FLAG(marker->flags, GLASSED_SCREEN_BEACON_TAKEN_BIT))", "if (0)"), "markers",
                     "a beacon the fire took"),
    "gulag-open": (("if (!TEST_FLAG(marker->flags, GLASSED_SCREEN_GULAG_CLOSED_BIT))", "if (1)"), "markers", "closed 1"),
    "gulag-uncrossed": (("glassed_map_line(view, x - 0.5f * height, y - 0.5f * height, x + 0.5f * height, y + 0.5f * height, "
                         "color);", ";"), "markers", "crossed by 1 lines"),
    "pod-falling": (("if (marker->state == GLASSED_SCREEN_POD_FALLING)", "if (0)"), "markers", "the falling pod's words"),
    "pod-clock": (("marker->seconds / 60, marker->seconds % 60", "marker->seconds % 60, marker->seconds / 60"), "markers",
                  "the pod to come's words"),
    # a called beacon still, or one the fire took beating
    "beat-still": (("return 0.5f - 0.5f * cosf(2.0f * GLASSED_MAP_PI * part);", "return 0.0f;"), "beacon-beat",
                   "a called beacon of height"),
    "beat-taken": (("else if (TEST_FLAG(marker->flags, GLASSED_SCREEN_BEACON_CALLED_BIT))",
                    "if (TEST_FLAG(marker->flags, GLASSED_SCREEN_BEACON_CALLED_BIT))"), "beacon-beat",
                   "a beacon the fire took beats"),
    # the prize's crown the Hunters' red, its key row left the Hunters', or a row of its own
    "prize-red": (("/* (the pods' colour: a thing to take) */\n\t\tglassed_map_sprite_draw(&glassed_map_crown, x, y, height, "
                   "0.0f,\n\t\t\tglassed_map_color(view, GLASSED_MAP_NEXT, 1.0f));",
                   "glassed_map_sprite_draw(&glassed_map_crown, x, y, height, 0.0f,\n\t\t\tglassed_map_color(view, "
                   "GLASSED_MAP_RED, 1.0f));"), "prize", "the prize's crown in"),
    "prize-key-unswapped": (("rows[index].kind == GLASSED_SCREEN_MARKER_HUNTERS && model->have_prize;", "FALSE;"), "prize",
                            "the key's row not the prize's"),
    "prize-key-row": (("\t\ty += tall;\n\t}", "\t\ty += prize ? 2.0f * tall : tall;\n\t}"), "prize", "the key grew a row"),
    # the pair's word gone with the first
    "hunters-first": (("\t\tif (!first)\n", "\t\tif (marker->index != 0)\n"), "hunters", "said 0 times"),
    "hunters-both": (("\t\tif (!first)\n", "\t\tif (0)\n"), "hunters", "said 2 times"),
    # the lines and the red waiting for the island
    "lines-wait": (("if (!cut || length <= 0.0f)", "if (!view->island || length <= 0.0f)"), "no-island", "no lines before"),
    "red-waits": (("\tif (model->fire != GLASSED_SCREEN_FIRE_NONE)\n", "\tif (view->island && model->fire != GLASSED_SCREEN_FIRE_NONE)\n"),
                  "no-island", "the glassed ground not shown"),
    # what holding action would do left under the panel
    "action-unsaid": (("\t\tif (!glassed_map_action(view))\n", "\t\tif (1)\n"), "action",
                      "853 x 480: the call for a Pelican not said"),
    "scores-unsaid": (("\t\tif (!glassed_map_action(view))\n", "\t\tif (glassed_map_action(view))\n"), "action",
                      "how to have the scores"),
    "scores-over": (("\t\tif (!glassed_map_action(view))\n", "\t\tglassed_map_action(view);\n"), "action", "under the call"),
    "action-compact": (("GLASSED_MAP_COMPACT_MARGIN, beam_turn);\n\t\tglassed_map_action(view);\n",
                        "GLASSED_MAP_COMPACT_MARGIN, beam_turn);\n"), "action", "853 x 240: the call for a Pelican not said"),
    "action-over": (("real x0 = layout->x0 + 140.0f * scale,", "real x0 = layout->x0 + 12.0f * scale,"), "action",
                    "over the footer's words"),
    "action-no-bar": (("\tif (progress >= 0.0f)\n\t{\n\t\treal bar", "\tif (0)\n\t{\n\t\treal bar"), "action", "no bar half along"),
    # a downed player's line left under it, or not in its colour
    "downed-unsaid": (("\tif (royale_player_state(player_index) == ROYALE_PLAYER_DOWNED)\n", "\tif (0)\n"), "downed",
                      "not told how long is left"),
    "revive-unsaid": (("\t\tif (progress > 0.0f)\n\t\t\tusnprintf(", "\t\tif (0)\n\t\t\tusnprintf("), "downed",
                      "not told of their revive"),
    "bleed-no-bar": (("progress = bleed > 0 ? (real)left / (real)bleed : 0.0f;", ";"), "downed", "no bar of what is left"),
    "action-watching": (("\tif (royale_player_state(player_index) != ROYALE_PLAYER_ALIVE)\n\t\treturn FALSE;\n", "\n"),
                        "action-words", "told to one watching"),
    # (up) the HUD under the results' scores, under a map gone, and after a match
    "up-for-ever": (("\t\trender.frame_index - glassed_map_held[local_player_index].frame_index <= 1;", "\t\tTRUE;"), "up",
                    "up two frames after"),
    "up-clear": (("return glassed_map_held[local_player_index].alpha >= 0.5f &&", "return"), "up", "mostly clear"),
    "up-kept": (("\tmemset(glassed_map_held, 0, sizeof(glassed_map_held));\n", "\n"), "up", "kept after the match"),
    "press-kept": (("\tmemset(glassed_map_presses, 0, sizeof(glassed_map_presses));\n", "\n"), "up", "kept after the match"),
    "names-kept": (("\tmemset(glassed_map_name_at, 0, sizeof(glassed_map_name_at));\n", "\n"), "up", "kept after the match"),
    "results-over": (("if (!glassed_map_shown(royale_glassed(), (short)royale_phase()) || !glassed ||", "if (!glassed ||"), "up",
                     "drawn over the results"),
    "timed-always": (("\tif (glassed_map_logs())\n", "\tif (1)\n"), "up", "timed with the log off"),
}


def b30():
    """the island file's fire, as the test reads it: its stages and surges, its land and its bounds"""
    text = read("port/assets/glassed/b30.toml")

    def numbers(key):
        return re.search(rf"^{key}\s*=\s*\[([^\]]*)\]", text, re.M).group(1)

    def braces(key):
        return "{ " + ", ".join(f"{float(value)}f" for value in numbers(key).split(",")) + " }"

    def value(key):
        return re.search(rf"^{key}\s*=\s*([-\d.]+)", text, re.M).group(1)

    stages = [dict(re.findall(r"^(\w+) = ([\d.]+)", part.split("\n[")[0], re.M)) for part in text.split("[[beam_stage]]")[1:]]
    surges = [int(number) for number in numbers("surge_stages").split(",")]
    gulag = surges[int(value("gulag_closes_at_surge")) - 1]
    rows = "".join("\t{ " + ", ".join(f"{float(stage[key])}f" for key in ("delay", "start", "end", "duration",
                                                                        "damage_per_second")) + " },\n" for stage in stages)
    return "\n".join([
        "static struct royale_beam_stage const b30_stages[] =\n{\n" + rows + "};",
        "#define B30_SURGES (" + " | ".join(f"(1L << {number})" for number in surges) + ")",
        f"#define B30_SURGE_COUNT {len(surges)}",
        f"#define B30_GULAG_SURGE {value('gulag_closes_at_surge')}",
        f"#define B30_GULAG_SECONDS {sum(int(float(stage['duration'])) for stage in stages[:gulag])}",
        f"#define B30_SECONDS {sum(int(float(stage['duration'])) for stage in stages)}",
        f"#define B30_RING_DISTANCE {float(value('beam_ring_distance'))}f",
        f"#define B30_LAND_MINIMUM {braces('land_min')}",
        f"#define B30_LAND_MAXIMUM {braces('land_max')}",
        f"#define B30_LAND_CORNERS {braces('land_corners')}",
        "#define B30_BOUNDS { " + braces("bounds_min") + ", " + braces("bounds_max") + " }"]) + "\n"


def without_includes(source):
    """a file's own text"""
    return re.sub(r'^#include [<"].*[>"].*$', "", source, flags=re.M)


def generated(fault=None):
    header = read("port/linux/game/royale.h")
    beam = read("port/linux/game/royale_beam.c")
    side = header[header.index("enum royale_side"):header.index("};", header.index("enum royale_side")) + 2]
    state = beam[beam.index("static struct\n{\n\tboolean running;"):]
    fire = "\n".join([
        without_includes(read("port/linux/game/bots_royale_rules.h")), without_includes(read("port/linux/game/bots_royale_rules.c")), side,
        enum_with(header, "ROYALE_BEAM_LINE = 0"), enum_with(header, "ROYALE_PLAYER_NONE = -1"),
        enum_with(header, "ROYALE_PHASE_NONE = -1"), structure(header, "royale_bounds"),
        structure(header, "royale_beam_stage"), structure(beam, "royale_beam_status"),
        re.search(r"static real const royale_beam_default_damage\[[^;]*;", beam).group(0),
        structure(beam, "royale_beam_geometry"), structure(read("port/linux/game/royale_beam.h"), "royale_beam_hud_state"),
        enum_with(beam, "ROYALE_BEAM_COLUMNS = 5"), state[:state.index("} royale_beam;") + len("} royale_beam;")],
        *(function(beam, "royale_beam_" + name) for name in (
            "status_at", "stage_move_start", "ring_status_at", "depth_at", "ring_reach", "ring_place", "margin_at",
            "refuge_at", "safe_way_at", "hud_away", "sweeping", "front", "target", "shape_depth", "depth", "ring_point",
            "surge_start", "gulag_closed_ticks", "question_fraction", "refuge", "safe_way", "hud_state"))])
    drawn = without_includes(read("port/linux/game/glassed_map_screen.c"))
    # (what puts a letter, a sprite or a quad on the screen is the test's)
    for name in ("glassed_map_quad", "glassed_map_text_height", "glassed_map_text_width", "glassed_map_text",
                 "glassed_map_sprite_draw", "glassed_map_triangle"):
        drawn = drawn.replace(function(drawn, name), "", 1)
    model = read("port/linux/game/glassed_screen.c")
    hud = read("port/linux/game/royale_hud.c")
    screen = "\n".join([
        without_includes(read("port/linux/game/glassed_map.h")), without_includes(read("port/linux/game/glassed_screen.h")),
        *(function(model, "glassed_screen_" + name) for name in (
            "map_point", "fire", "pod_state", "add", "model_make", "way")),
        function(hud, "royale_hud_action_words"),
        function(read("port/linux/game/glassed_map.c"), "glassed_map_place"), drawn,
        "".join(re.findall(r"^#define ROYALE_HUD_(?:WAYPOINT|BEAM|COUNT|TIMER|GULAG)\w* .*\n",
                           read("port/linux/game/royale_hud.h") + hud, re.M)),
        enum_with(hud, "ROYALE_HUD_NUMBER_LEADING_ZEROS = 1 << 0"),
        re.search(r"^#define ROYALE_HUD_ROW_COUNTDOWN .*$", header, re.M).group(0), function(hud, "royale_hud_draw_beam")])
    return ("fire.inc", fire), ("b30.inc", b30()), ("screen.inc", mutated(screen, *fault) if fault else screen)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_map_words", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_map_words", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_map_words with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, \
        f"glassed_map_words with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
