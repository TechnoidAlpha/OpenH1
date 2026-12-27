"""Glassed's map screen (port/linux/game/glassed_map.c, glassed_map_screen.c): the world's places on the map and in the
picture from above, the contour lines' heights as the texture's own rows are made, the glassed ground's red, the rings, the
screen's layout in each view, and the scoreboard's control through game_engine.c's own frame: the map while it is held in a
Glassed game, the scores after a tap and in every other; and that the game still asks each of its parts. How the island is made is
test_glassed_map_making.py's, what the screen says test_glassed_map_words.py's."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["box", "place", "off-map", "picture", "contours", "wash", "ring", "names", "facing", "fire-metres",
         "layout", "shown", "held-glassed", "held-royale", "held-results", "tap-hold", "tap-alone", "tap-quiet", "tap-split"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # the margin of sea left out of a marker's place
    "place-no-margin": (("- box->x0) / box->width;", "- land_minimum[0]) / box->width;"), "place", "on the map at"),
    # the south up
    "place-south-up": (("(box->y1 - (land_maximum[1] - v *", "(box->y1 - (land_minimum[1] + v *"), "place", "on the map at"),
    # a marker a unit off the names and the texture
    "marker-off": (("*view_x = view->layout.map_x0 + across *", "*view_x = view->layout.map_x0 + 2.0f + across *"), "place",
                   "the same place's name"),
    # the names' places with the margin left out
    "name-off": (("(x - view->box.x0) * view->layout", "(x - view->land_minimum[0]) * view->layout"), "place",
                 "the same place's name"),
    # a marker left over the words
    "off-map": (("*x = PIN(*x, layout->map_x0 + inset, layout->map_x1 - inset);", ";"), "off-map", "a marker off the map"),
    # the picture sampled as if the island were flat
    "picture-flat": (("real depth = MAX(camera_z - z, 1.0f);", "real depth = MAX(camera_z, 1.0f);"), "picture",
                     "high ground not farther out"),
    # the minor lines every 5
    "minor-step": (("#define GLASSED_MAP_MINOR 6.0f", "#define GLASSED_MAP_MINOR 5.0f"), "contours", "no minor line at"),
    # the major lines every 12
    "major-step": (("#define GLASSED_MAP_MAJOR 15.0f", "#define GLASSED_MAP_MAJOR 12.0f"), "contours", "major line at"),
    # the lines' first height left out
    "contour-offset": (("along = (height - offset) / step;", "along = height / step;"), "contours", "no minor line at"),
    # the minor lines as strong as the major ones
    "minor-strength": (("#define GLASSED_MAP_MINOR_STRENGTH 0.5f", "#define GLASSED_MAP_MINOR_STRENGTH 1.0f"), "contours",
                       "as strong as a major one"),
    # the coast a unit up the beach
    "coast-up": (("coast = (height - GLASSED_MAP_SEA) / slope;", "coast = (height - 1.0f) / slope;"), "contours",
                 "the coast not lit"),
    # the rows' contours never asked for
    "contour-unused": (("minor = glassed_map_contour(height, slope, GLASSED_MAP_MINOR,", "minor = 0.0f * glassed_map_contour("
                        "height, slope, GLASSED_MAP_MINOR,"), "contours", "no minor line at"),
    # the red ahead of the fire
    "wash-outside": (("glassed = glassed_map.wash_reach - sqrtf(", "glassed = -glassed_map.wash_reach + sqrtf("), "wash", "not red"),
    # the red made once and never again
    "wash-once": ((" && now - glassed_map.wash_at < GLASSED_MAP_WASH_EVERY)", ")"), "wash", "not made again after a second"),
    # the red made every frame
    "wash-always": ((" && now - glassed_map.wash_at < GLASSED_MAP_WASH_EVERY)", " && 0)"), "wash",
                    "made again within the second"),
    # the red all made in one frame
    "wash-hitch": (("#define GLASSED_MAP_WASH_ROWS 36", "#define GLASSED_MAP_WASH_ROWS 1000"), "wash",
                   "the red made in one frame"),
    # the lines drawn through the markers
    "ring-gaps": (("if (dx * dx + dy * dy < view->gap_radius[index] * view->gap_radius[index])\n\t\t\treturn FALSE;",
                   ";"), "ring", "a piece through a marker"),
    # the lines drawn off the map
    "ring-off-map": (("if (x < layout->map_x0 || x > layout->map_x1 || y < layout->map_y0 || y > layout->map_y1)",
                      "if (0)"), "ring", "a piece off the map"),
    # the next surge's line whole
    "ring-dashes": (("(!dashed ||\n\t\t\tfmodf(", "(1 ||\n\t\t\tfmodf("), "ring", "dashed,"),
    # the names left under the markers
    "name-under": ((">= (index < 0 ? 0.0f : GLASSED_MAP_NAME_ROOM * scale))", ">= -1000.0f)"), "names",
                   "a name left on a standing marker"),
    # a name back at its own place as soon as it may
    "name-flickers": (("for (index = -1; index < (short)NUMBEROF(glassed_map_name_moves)",
                       "for (index = 0; index < (short)NUMBEROF(glassed_map_name_moves)"), "names", "a name moved"),
    # a name driven about by the players
    "name-chased": (("if (label->moves == moves)", "if (1)"), "names", "a name moved for a player passing"),
    # the viewer's arrow the wrong way about, north and south
    "facing-mirrored": (("glassed_map_turn(cosf(marker->facing), -sinf(marker->facing))",
                         "glassed_map_turn(cosf(marker->facing), sinf(marker->facing))"), "facing", "the arrow points"),
    # ... and a quarter turn off
    "facing-turned": (("return atan2f(down, across) - 0.5f * GLASSED_MAP_PI;", "return atan2f(down, across);"), "facing",
                      "the arrow points"),
    # the way to the ring's point given for the way to the fire
    "fire-from-point": (("(y - ring_y) * (y - ring_y)) - radius;", "(y - ring_y) * (y - ring_y));"), "fire-metres",
                        "the fire"),
    # split screen given the whole panel
    "layout-no-compact": (("layout->compact = scale < GLASSED_MAP_COMPACT_UNDER;", "layout->compact = FALSE;"), "layout",
                          "compact"),
    # the map stretched to its room
    "layout-shape": (("height = box_height * layout->units_per_world;\n\t\tlayout->map_x0 = x +",
                      "height = 350.0f * scale;\n\t\tlayout->map_x0 = x +"), "layout", "out of shape"),
    # the map up in every game
    "shown-royale": (("return glassed && phase > ROYALE_PHASE_NONE", "return phase > ROYALE_PHASE_NONE"), "shown",
                     "shown in Royale"),
    "held-in-royale": (("return glassed && phase > ROYALE_PHASE_NONE", "return phase > ROYALE_PHASE_NONE"), "held-royale",
                       "the map drawn in Royale in"),
    # the rule not asked as the control is held
    "rule-skipped": (("if (!glassed_map_shown(royale_glassed(), (short)royale_phase()) || !glassed ||", "if (!glassed ||"),
                     "held-results", "the results"),
    # the map over the results
    "shown-results": ((" && phase < ROYALE_PHASE_RESULTS;", ";"), "shown", "shown in phase"),
    # the control no longer brings the map
    "hook-gone": (("if (glassed_map_draw((short)local_player_index, alpha))", "if (0)"), "held-glassed",
                  "the map drawn in"),
    # (the tap) counted in frames, or not waited for: the map flashes up
    "tap-frames": (("press->seconds += seconds;", "press->seconds += 1.0f / 30.0f;"), "tap-hold", "a second: "),
    "tap-flashes": (("#define GLASSED_MAP_TAP_SECONDS 0.2f", "#define GLASSED_MAP_TAP_SECONDS 0.0f"), "tap-hold",
                    "a tap has"),
    # ... not known, or known for ever, or any press taken for one
    "tap-unknown": (("press->tapped = press->seconds < GLASSED_MAP_TAP_SECONDS;", "press->tapped = FALSE;"), "tap-hold",
                    "held after a tap"),
    "tap-for-ever": ((" && press->seconds + seconds <= GLASSED_MAP_TAP_AGAIN_SECONDS)", ")"), "tap-alone", "long after a tap"),
    "tap-any-press": (("press->tapped = press->seconds < GLASSED_MAP_TAP_SECONDS;", "press->tapped = TRUE;"), "tap-alone",
                      "a hold soon after a hold"),
    # the map still said to be up once it has gone
    "map-stays": (("\tif (!glassed_map_presses[local_player_index].held)\n\t\tglassed_map_presses[local_player_index].shows = "
                     "_glassed_map_shows_nothing;\n", "\n"), "tap-alone", "a tap after the map has gone"),
    # the scores lost to a frame of no time
    "scores-lost": (("\tif (!glassed_map_presses[local_player_index].held)\n", "\n"), "tap-hold", "held after a tap"),
    # a tap fading the names out, and the map half up as it opens
    "tap-fades": (("\t*fade = 0.0f;\n\treturn FALSE;\n", "\treturn held;\n"), "tap-quiet", "a tap fades the names out"),
    "fade-kept": (("\t*fade = 0.0f;\n\treturn FALSE;\n", "\treturn FALSE;\n"), "tap-quiet", "soon after the scores the map at"),
    # the results' scores waiting as the map does
    "results-wait": (("\tif (!glassed_map_shown(royale_glassed(), (short)royale_phase()))\n\t\treturn held;\n", "\n"),
                     "held-results", "the results: "),
    # one player's control for all
    "tap-shared": (("&glassed_map_presses[local_player_index], held", "&glassed_map_presses[0], held"), "tap-split", "maps"),
    # the control kept in Royale
    "tap-in-royale": (("\tif (!glassed_map_shown(royale_glassed(), (short)royale_phase()))\n\t\treturn held;\n", "\n"),
                      "held-royale", "Royale's scores drawn in"),
    # the control not told of
    "control-gone": (("gamepad && gamepad->buttons[_gamepad_binary_button_back],", "FALSE,"), "held-glassed",
                     "the map drawn in"),
    # the scores drawn over it
    "scores-too": (("\t\t\tgame_engine_scoreboard_closed(local_player_index);\n\t\telse\n\t\t\tgame_engine_rasterize",
                    "\t\t\tgame_engine_scoreboard_closed(local_player_index);\n\t\tgame_engine_rasterize"), "held-glassed",
                   "the scores drawn over the map"),
    # the map left up with the control let go
    "never-faded": (("fade -= 0.06666667f", "fade -= 0.0f"), "held-glassed", "not faded out"),
}

MAP = "port/linux/game/glassed_map.c"
SCREEN = "port/linux/game/glassed_map_screen.c"
RENDER = "source/render/render.c"


def defines(source):
    """the source's GLASSED_MAP_ #defines of plain values (one over two lines too)"""
    return "".join(re.findall(r"^#define GLASSED_MAP_\w+ (?:[^\n]*\\\n)*[^\n]*\n", source, re.M))


def definition(source, start, end="};"):
    """a file's own definition, from its first words to its end"""
    at = source.index(start)
    return source[at:source.index(end, at) + len(end)] + "\n"


def generated(fault=None):
    header = read("port/linux/game/glassed_map.h")
    island = read(MAP)
    screen = read(SCREEN)
    engine = read("source/game/game_engine.c")
    parts = [("structures.inc", "\n\n".join([
        defines(header), defines(island), defines(read(SCREEN).replace("GLASSED_SCREEN_MAXIMUM_MARKERS", "18")),
        enum_with(read("port/linux/game/royale.h"), "ROYALE_PHASE_NONE = -1"),
        structure(header, "glassed_map_box"), structure(header, "glassed_map_layout"),
        enum_with(header, "_glassed_map_shows_nothing,"), structure(header, "glassed_map_press"),
        structure(screen, "glassed_map_label"), structure(screen, "glassed_map_view"),
        definition(screen, "static real const glassed_map_name_moves[][2] ="),
        enum_with(island, "_glassed_map_off,"), enum_with(island, "_glassed_map_shade_lines,"),
        definition(island, "static struct\n{\n\tshort stage;", "} glassed_map;"),
        definition(screen, "static struct\n{\n\tlong frame_index;\n\treal alpha;", "} glassed_map_held[MAXIMUM_LOCAL_PLAYERS];"),
        definition(screen, "static struct glassed_map_press", "glassed_map_presses[MAXIMUM_LOCAL_PLAYERS];")])),
        ("generated.inc", "\n\n".join([
            function(read("port/linux/game/glassed_screen.c"), "glassed_screen_map_point"),
            *(function(island, name) for name in (
                "glassed_map_box_make", "glassed_map_place", "glassed_map_picture_place", "glassed_map_contour",
                "glassed_map_spline", "glassed_map_grey", "glassed_map_picture_grey", "glassed_map_static",
                "glassed_map_shade_lines_row", "glassed_map_land_known", "glassed_map_land_at", "glassed_map_wash")),
            *(function(screen, name) for name in (
                "glassed_map_shown", "glassed_map_fire_metres", "glassed_map_layout_make", "glassed_map_world_point", "glassed_map_model_point",
                "glassed_map_keep", "glassed_map_gap_add", "glassed_map_label_add", "glassed_map_name_room",
                "glassed_map_name_place", "glassed_map_turn", "glassed_map_beat", "glassed_map_marker", "glassed_map_line_open",
                "glassed_map_ring", "glassed_map_press_update", "glassed_map_control", "glassed_map_draw", "glassed_map_let_go")),
            function(engine, "game_engine_post_rasterize_in_game")]))]
    # (the harness reads the sources with CRLF as LF)
    if fault:
        at = [index for index, (_, text) in enumerate(parts) if fault[0] in text]
        if len(at) != 1:
            raise LookupError(f"negative control no longer applies (in {len(at)} parts): {fault[0]!r}")
        parts[at[0]] = (parts[at[0]][0], mutated(parts[at[0]][1], *fault))
    return tuple(parts)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_map", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_map", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_map with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"glassed_map with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"


# what the game must still call, and where: (the file, the function it is called in, the call). Each is taken out in turn
# below, and must be missed
CALLS = {
    "the module starts with the match": ("port/linux/game/royale.c", None, "\tglassed_map_start();\n"),
    "and stops with it": ("port/linux/game/royale.c", None, "\tglassed_map_reset();\n"),
    "each row has its lines": (MAP, "glassed_map_shade_step", "glassed_map_shade_lines_row(glassed_map.shade_row);"),
    "the picture is sampled where the world is": (MAP, "glassed_map_picture_grey", "glassed_map_picture_place("),
    "the camera is the map's box": (MAP, "glassed_map_step", "glassed_map_camera();"),
    "the markers are placed by the rule": (SCREEN, "glassed_map_screen", "glassed_map_model_point(view, model->markers[index].u"),
    "the markers are kept on the map": (SCREEN, "glassed_map_screen",
                                        "glassed_map_keep(view, &marker_x[index], &marker_y[index]);"),
    "the names are placed by the world": (SCREEN, "glassed_map_names", "glassed_map_world_point(view, name->x, name->y"),
    "the names keep clear of the markers": (SCREEN, "glassed_map_names",
                                            "*at = glassed_map_name_place(view, *at, &x, &y, half, tall);"),
    "every marker takes its room": (SCREEN, "glassed_map_screen",
                                    "glassed_map_marker_label(view, &model->markers[index], marker_x[index], marker_y[index]);"),
    "the fire's distance is the ring's": (SCREEN, "glassed_map_words",
                                          "glassed_map_fire_metres(ring.x, ring.y, model->radius, origin.x, origin.y)"),
    "the gulag is on it if the match has one": ("port/linux/game/glassed_screen.c", "glassed_screen_model_build",
                                                "\tinput.have_gulag = royale_gulag_played();\n"),
    "the beacons are on it for a player with a squad-mate still in the game": (
        "port/linux/game/glassed_screen.c", "glassed_screen_model_build",
        "\tinput.have_squadmate = glassed_screen_has_squadmate(royale_phase() > ROYALE_PHASE_LOBBY, royale_solos(),\n"
        "\t\tmate != NONE && royale_player_state(mate) != ROYALE_PLAYER_ELIMINATED);\n"),
    "and that mate is the viewer's": ("port/linux/game/glassed_screen.c", "glassed_screen_model_build",
                                        "\tmate = royale_squadmate_of(viewer);\n"),
    "the Hunters are in its key with the Covenant": (
        "port/linux/game/glassed_screen.c", "glassed_screen_model_build",
        "\tinput.have_hunters = !TEST_FLAG(game_variant_options_get()->glassed_left_out, _glassed_left_out_covenant_bit);\n"),
    "the red is refreshed": (SCREEN, "glassed_map_screen", "wash = glassed_map_wash("),
    "the fire's front is drawn": (SCREEN, "glassed_map_screen",
                                  "glassed_map_ring(view, ring_x, ring_y, model->radius * layout->units_per_world, FALSE,"),
    "the next surge is drawn": (SCREEN, "glassed_map_screen",
                                "glassed_map_ring(view, ring_x, ring_y, model->target_radius * layout->units_per_world, TRUE,"),
    "the HUD's own words give way to it": ("port/linux/game/royale_hud.c", "royale_hud_draw",
                                           "if (glassed_map_up(local_player_index))"),
    "the line of one watching gives way to it": ("port/linux/game/dead_spectate.c", "dead_spectate_draw",
                                                 "if (glassed_map_up(local_player_index))"),
    "what holding action would do is the HUD's": ("port/linux/game/royale_hud.c", "royale_hud_draw_state",
                                                  "if (royale_hud_action_words(player_index, text, (short)NUMBEROF(text), "
                                                  "&progress))"),
    "the picture is drawn before a view": (RENDER, "render_frame", "render_glassed_map(window);"),
    "the VR mode's frames make it too": (RENDER, "render_frame", "glassed_map_frame_without_views();"),
    "what moves is left out of it": ("source/render/render_objects.c", "find_rendered_objects",
                                     "&& !glassed_map_hides_object(object_index))"),
    "the lights of it are": ("source/objects/object_lights.c", "lights_preprocess_scene",
                             "if (glassed_map_drawing())\n\t\tlights_globals.scene_point_light_count = 0;"),
    "and the port's own are": ("port/linux/game/dynamic_lights.c", "dynamic_lights_submit",
                               "unlit = render_enumerate_unlit() || glassed_map_drawing();"),
    "the HUD's way to safe ground is the map's": ("port/linux/game/royale_hud.c", "royale_hud_draw_beam",
                                                  "ground = glassed_map_safe_way(local_player_index, &origin, &beam);"),
    "the bodies on their way out are": ("port/linux/game/render_interpolation.c", "render_interpolation_ghosts_draw",
                                        "|| glassed_map_drawing())\n\t\treturn;"),
    "a texture still to come is told of": ("source/cache/xbox_texture_cache.c", "_texture_cache_bitmap_get_hardware_format",
                                           "\tif (!hardware_format && load)\n\t\tglassed_map_texture_missing();\n\n"),
    "and the classic maps' is": ("source/cache/xbox_texture_cache.c", "_texture_cache_bitmap_get_hardware_format",
                                 "\t\tif (!hardware_format && load)\n\t\t\tglassed_map_texture_missing();"),
    "its fog is cleared": (RENDER, "render_player_frame", "if (glassed_map_drawing())\n\t\tmemset(&render.fog, 0, sizeof(render.fog));"),
    "nothing of the game moves for it": ("port/linux/game/spartan_link.c", "spartan_link_drawing",
                                         "return spartan_link.drawing || glassed_map_drawing();"),
}


def called(text, call):
    return text.count(call) == 1


@pytest.mark.parametrize("what", CALLS)
def test_the_game_asks_the_rules(what):
    path, inside, call = CALLS[what]
    text = function(read(path), inside) if inside else read(path)
    assert called(text, call), f"{what}: {path} no longer has {call!r} once in {inside or 'it'}"
    # (and the test sees it gone)
    assert not called(text.replace(call, "", 1), call)


# what is drawn of the players, their shots and the fire, none of it in the picture: the one block of render_window that the
# picture's drawing passes over holds each
EFFECTS = ["game_engine_post_rasterize_objects();", "weather_particle_systems_render();", "render_particles();",
           " particle_systems_render();", "render_contrails_normal();", "royale_beam_render();", "royale_fx_render();"]


@pytest.mark.parametrize("effect", EFFECTS)
def test_the_picture_has_no_effects(effect):
    window = function(read(RENDER), "render_window")
    start = window.index("if (!glassed_map_drawing())\n\t\t{\n")
    block = window[start:window.index("\n\t\t}\n", start)]
    assert window.count(effect) == block.count(effect) == 1, f"{effect} drawn in the map's picture"
