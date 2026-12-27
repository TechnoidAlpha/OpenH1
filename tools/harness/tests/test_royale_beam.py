"""The real sweep of Royale's glassing beam (port/linux/game/royale_beam.c): where the front is at a tick (each stage
holds, then moves), how far a point is behind it (out of the bounds counts as behind), the damage a player takes
standing still, and the side drawn from the game's seed; the questions every part asks of it, a line's the bots' old
answers; and Glassed's ring: its sweep (creeps hold, surges move, the countdown to the next surge, the target where it
lands), its point off the map from the seed, its questions from each side and a corner, its arc in the bounds, and the
fire kept off the gulag's players; its reach over the land (a box with its corners cut), the land sweep on b30 (land ahead
of the fire at each surge, all round), its refuge always on the land and the nearest safe point, and the HUD's way out
past the farther of the creep and the surge. And Glassed's sealed door: its glow's columns kept on the passage's floor,
a pocket over it left out, and its strip broken only where a column was left out. And the burning edges' eight bands:
each point of the edges under one band alone, its nearest edge's, the corners square; and how near the fire is for
them: a ring's by its front alone, never by the map's edge."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["hold", "move", "end", "depth", "damage", "side", "line-questions", "ring-status", "ring-point",
         "ring-questions", "ring-arc", "gulag-no-fire", "land-reach", "land-sweep", "land-refuge", "hud-away", "margin-ahead",
         "door-keep", "door-apart", "glow-bands", "glow-fire-alone", "readers"]

# the code taken apart, and the case that must catch each fault
NEGATIVE_CONTROLS = {
    # (the readers) a surge not counted on the tick it starts
    "surge-counted-late": (("!= NONE && royale_beam.ticks >= start)", "!= NONE && royale_beam.ticks > start)"), "readers"),
    # the stage count given as a stage once the sweep is done
    "stage-past-the-last": (("(short)MIN(royale_beam.status.stage, royale_beam.stage_count - 1)",
                             "royale_beam.status.stage"), "readers"),
    # the first surge given as the last
    "last-surge-the-first": (("royale_beam_surge_start(royale_beam.surge_count)", "royale_beam_surge_start(1)"),
                             "readers"),
    # the gulag closed a surge early
    "gulag-closes-early": (("royale_beam_surge_start(royale_beam.gulag_surge)",
                            "royale_beam_surge_start((short)(royale_beam.gulag_surge - 1))"), "readers"),
    # a damage tag given with no beam
    "damage-with-no-beam": (("return royale_beam.running ? royale_beam.damage : NONE;", "return royale_beam.damage;"),
                            "readers"),
    # the hold skipped: the front moves from the first tick
    "no-hold": (("if (ticks < hold)", "if (FALSE)"), "hold"),
    # the move's progress from the wrong end
    "move-backward": (("stage->start + (stage->end - stage->start) * (real)ticks / (real)move",
                       "stage->end - (stage->end - stage->start) * (real)ticks / (real)move"), "move"),
    # the front reset after the last stage
    "end-reset": (("status->front = stage->end;\n\t\tstatus->target = stage->end;",
                   "status->front = stages[0].start;\n\t\tstatus->target = stage->end;"), "end"),
    # the front measured from the far side
    "depth-flipped": (("depth = front * length - from_side;", "depth = from_side - front * length;"), "depth"),
    # out of the bounds forgotten
    "no-outside": (("return MAX(depth, outside);", "return depth + 0.0f * outside;"), "depth"),
    # the config's damage ignored (the defaults' only)
    "default-damage-only": (("stage->damage_per_second > 0.0f ?", "FALSE ?"), "damage"),
    # the seed ignored: always the first side
    "side-unseeded": (("return allowed[hash % (unsigned long)count];", "return allowed[0];"), "side"),
    # a line's questions asked of the wrong side
    "line-wrong-side": (("return bots_royale_beam_margin(geometry->side, fraction",
                         "return bots_royale_beam_margin((short)((geometry->side + 1) & 3), fraction"), "line-questions"),
    # a line's way to safety toward its side
    "line-way-reversed": (("case ROYALE_SIDE_NORTH: way->j = -1.0f; break;", "case ROYALE_SIDE_NORTH: way->j = 1.0f; break;"),
                          "line-questions"),
    # (the ring) a creep counted as moving, as Royale's stages would
    "ring-creep-moving": (("\t\tstatus->moving = FALSE;\n\t\tstatus->ticks_to_move = royale_beam_stage_move_start",
                           "\t\tstatus->ticks_to_move = royale_beam_stage_move_start"), "ring-status"),
    # the countdown left at Royale's (none while a creep moves)
    "ring-no-countdown": (("\t\tstatus->ticks_to_move = royale_beam_stage_move_start(stages, stage_count, ticks_per_second, "
                           "index) - ticks;", ""), "ring-status"),
    # the target where the creep ends, not where the next surge lands
    "ring-target-creep": (("\t\tstatus->target = stages[index].end;\n", ""), "ring-status"),
    # the reach measured from the beam's point, not from the box's nearest edge
    "ring-reach-from-point": (("return geometry->nearest + fraction * (geometry->farthest - geometry->nearest);",
                               "return fraction * geometry->farthest;"), "ring-questions"),
    # the seed ignored: always the same point
    "ring-unseeded": (("return (real)(hash & 0xFFFFFF) / 16777216.0f;", "return 0.5f;"), "ring-point"),
    # the corners' quarter circles left out: the point off a corner too far
    "ring-square-corners": (("\t\tgeometry->point.x = corner.x + distance * cosf(angle);\n"
                             "\t\tgeometry->point.y = corner.y + distance * sinf(angle);",
                             "\t\tgeometry->point.x = corner.x + distance * (cosf(angle) < 0 ? -1 : 1);\n"
                             "\t\tgeometry->point.y = corner.y + distance * (sinf(angle) < 0 ? -1 : 1);"), "ring-point"),
    # safety toward the beam
    "ring-way-toward-beam": (("\t\tway->i = x - geometry->point.x;\n\t\tway->j = y - geometry->point.y;",
                              "\t\tway->i = geometry->point.x - x;\n\t\tway->j = geometry->point.y - y;"),
                             "ring-questions"),
    # the arc drawn off the bounds too
    "ring-arc-unclipped": (("return point->x >= geometry->box.minimum_x",
                            "return point->x >= geometry->box.minimum_x - 1000.0f"), "ring-arc"),
    # the span to one side of the box's middle only
    "ring-span-half": (("\t\t*least = MIN(*least, angle);", "\t\t*least = MIN(*least, 0.0f * angle);"), "ring-arc"),
    # (the land) its cut corners left uncut: the reach to the box's corner
    "land-corners-uncut": (("land->limit[index] = corners && corners[index / 2] < corner ? corners[index / 2] : corner;",
                            "land->limit[index] = corners ? corner : corner;"), "land-reach"),
    # the land's nearest point only ever a corner
    "land-nearest-corners-only": (("along = length2 > 0.000001f ? bots_royale_clamp(((*x - ax) * dx + (*y - ay) * dy) / length2, "
                                   "0.0f, 1.0f) : 0.0f;", "along = 0.0f;"), "land-reach"),
    # the sweep's end short of the land's last corner
    "sweep-short": (("return geometry->nearest + fraction * (geometry->farthest - geometry->nearest);",
                     "return geometry->nearest + fraction * 0.9f * (geometry->farthest - geometry->nearest);"), "land-sweep"),
    # a refuge left off the land
    "refuge-off-land": (("if (distance2 < *best && bots_royale_land_contains(inner, x, y) &&", "if (distance2 < *best && (bots_royale_land_contains(inner, x, y) || 1) &&"),
                        "land-refuge"),
    # the far corner instead of sliding along the edge
    "refuge-far-corner": (("*x = best < 1.0e30f ? best_x : far_x;", "*x = far_x;"), "land-refuge"),
    # (the HUD) a ring's way out of the creep only, short of where the surge lands
    "hud-away-creep": (("return MAX(depth, target_depth);", "return depth + 0.0f * target_depth;"), "hud-away"),
    # the gulag's players burning
    "gulag-burns": (("return state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED;",
                     "return state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED || state == ROYALE_PLAYER_GULAG;"),
                    "gulag-no-fire"),
    # (the margin ahead) counted from the match's start, not PLAY's
    "ahead-from-match-start": (("ticks += MAX(royale_match_time() - play_start, 0);", "ticks += MAX(royale_match_time(), 0);"),
                               "margin-ahead"),
    # only the ticks ahead, not the time already played
    "ahead-time-played-dropped": (("ticks += MAX(royale_match_time() - play_start, 0);", ""), "margin-ahead"),
    # the front now, not then
    "ahead-front-now": (("return royale_beam_margin_at(&royale_beam.geometry, status.front, point->x, point->y);",
                         "return royale_beam_margin_at(&royale_beam.geometry, royale_beam.status.front, point->x, point->y);"),
                        "margin-ahead"),
    # (the sealed door's glow) a pocket over the passage kept: any floor with headroom
    "door-pocket-kept": (("\t\t\tfloors[column] <= lowest + ROYALE_BEAM_DOOR_FLOOR_SLACK;", "\t\t\tTRUE;"), "door-keep"),
    # the side's lowest floor taken from a column with no headroom
    "door-lowest-any": (("if (tops[column] - floors[column] >= ROYALE_BEAM_DOOR_HEADROOM && (!any || floors[column] < lowest))",
                         "if (!any || floors[column] < lowest)"), "door-keep"),
    # the strip's break by the usual spacing, not the side's own: a long side drawn as nothing
    "door-apart-fixed-spacing": (("return fabsf(along) > 1.5f * spacing;", "return fabsf(along) > 1.5f * 0.25f;"),
                                 "door-apart"),
    # the break measured across the side too: a column further out breaks the strip
    "door-apart-across": (("return fabsf(along) > 1.5f * spacing;",
                           "return fabsf(b->x - a->x) + fabsf(b->y - a->y) > 1.5f * spacing;"),
                          "door-apart"),
    # (the burning edges) the top and bottom strips across the whole screen, as before: the corners drawn twice, in steps
    "glow-top-whole-width": (("strips[0].x0 = (short)(screen->x0 + inset); strips[0].x1 = (short)(screen->x1 - inset);",
                              "strips[0].x0 = screen->x0; strips[0].x1 = screen->x1;"), "glow-bands"),
    # the sides from the band's own edge: their ends under the top and bottom strips too
    "glow-sides-overlap": (("strips[2].y0 = (short)(screen->y0 + inset + thickness); "
                            "strips[2].y1 = (short)(screen->y1 - inset - thickness);",
                            "strips[2].y0 = (short)(screen->y0 + inset); strips[2].y1 = (short)(screen->y1 - inset);"),
                           "glow-bands"),
    # the sides short of the top and bottom: a gap at each corner
    "glow-sides-short": (("strips[2].y0 = (short)(screen->y0 + inset + thickness); "
                          "strips[2].y1 = (short)(screen->y1 - inset - thickness);",
                          "strips[2].y0 = (short)(screen->y0 + inset + 2 * thickness); "
                          "strips[2].y1 = (short)(screen->y1 - inset - 2 * thickness);"), "glow-bands"),
    # the bands not stepped in: all on the screen's very edge
    # (the burning edges' distance) the map's edge taken for the fire, as before
    "glow-by-the-map-edge": (("\treturn MIN(-royale_beam_margin_at(geometry, fraction, x, y), 0.0f);", "\treturn depth;"),
                             "glow-fire-alone"),
    # a line's taken by its front alone too
    "glow-line-changed": (("if (depth > 0.0f || geometry->shape != ROYALE_BEAM_RING)", "if (depth > 0.0f)"),
                          "glow-fire-alone"),
    # a burning player's glow by the front, not the depth
    "glow-burning-by-the-front": (("if (depth > 0.0f || geometry->shape != ROYALE_BEAM_RING)",
                                   "if (geometry->shape != ROYALE_BEAM_RING)"), "glow-fire-alone"),
    "glow-not-inset": (("\tshort inset = (short)(band * thickness);\n", "\tshort inset = (short)(0 * band * thickness);\n"),
                       "glow-bands"),
}


def generated(fault=None):
    header = read("port/linux/game/royale.h")
    source = read("port/linux/game/royale_beam.c")
    side_enum = header[header.index("enum royale_side"):header.index("};", header.index("enum royale_side")) + 2]
    defaults = re.search(r"static real const royale_beam_default_damage\[[^;]*;", source).group(0)
    # (the bots' pure rules, whose arithmetic the questions use)
    rules = read("port/linux/game/bots_royale_rules.h") + \
        re.sub(r'^#include [<"].*[>"]$', "", read("port/linux/game/bots_royale_rules.c"), flags=re.M)
    code = "\n".join([
        rules,
        side_enum,
        enum_with(header, "ROYALE_BEAM_LINE = 0"),
        enum_with(header, "ROYALE_PLAYER_NONE = -1"),
        structure(header, "royale_bounds"),
        structure(header, "royale_beam_stage"),
        structure(source, "royale_beam_status"),
        defaults,
        function(source, "royale_beam_status_at"),
        function(source, "royale_beam_stage_move_start"),
        function(source, "royale_beam_ring_status_at"),
        function(source, "royale_beam_depth_at"),
        function(source, "royale_beam_choose_side"),
        structure(source, "royale_beam_geometry"),
        function(source, "royale_beam_ring_reach"),
        function(source, "royale_beam_ring_share"),
        function(source, "royale_beam_ring_place"),
        function(source, "royale_beam_ring_span"),
        function(source, "royale_beam_ring_front_point"),
        function(source, "royale_beam_margin_at"),
        function(source, "royale_beam_refuge_at"),
        function(source, "royale_beam_safe_way_at"),
        function(source, "royale_beam_state_burns"),
        function(source, "royale_beam_hud_away"),
        *re.findall(r"^#define ROYALE_BEAM_DOOR_(?:HEADROOM|FLOOR_SLACK) .*$", source, re.M),
        function(source, "royale_beam_door_keep"),
        function(source, "royale_beam_door_apart"),
        function(source, "royale_beam_glow_band"),
        function(source, "royale_beam_glow_depth"),
    ])
    ahead = function(source, "royale_beam_margin_ahead")
    readers = "\n".join(function(source, name) for name in [
        "royale_beam_sweeping", "royale_beam_surge_start", "royale_beam_gulag_closed_ticks", "royale_beam_surges_started",
        "royale_beam_stage_now", "royale_beam_last_surge_start", "royale_beam_damage_definition"])
    if fault and fault[0] in ahead:
        ahead = mutated(ahead, *fault)
    elif fault and fault[0] in readers:
        readers = mutated(readers, *fault)
    elif fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code), ("under_test_ahead.inc", ahead), ("under_test_readers.inc", readers))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_beam", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_beam", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_beam with a fault ({control}) passed '{case}': the test cannot see it"


def edges(beam):
    """The screen's burning edges by the fire alone: [] if the draw asks royale_beam_glow_depth and takes the edges'
    strength from its answer."""
    draw = function(beam, "royale_beam_draw")
    found = []
    for line in ("glow = royale_beam_glow_depth(&royale_beam.geometry, royale_beam.status.front, depth, eye.x, eye.y);",
                 "if (glow > -40.0f)", "real strength = glow > 0.0f ? 1.0f : 1.0f + glow / 40.0f;"):
        if line not in draw:
            found.append(f"{line} is not in the draw")
    return found


def test_the_edges_follow_the_fire():
    assert edges(read("port/linux/game/royale_beam.c")) == []


EDGE_CONTROLS = {
    "edges-by-the-depth": ("if (glow > -40.0f)", "if (depth > -40.0f)"),
    "strength-by-the-depth": ("real strength = glow > 0.0f ? 1.0f : 1.0f + glow / 40.0f;",
                              "real strength = depth > 0.0f ? 1.0f : 1.0f + depth / 40.0f;"),
    "glow-never-asked": ("\t\t\tglow = royale_beam_glow_depth(&royale_beam.geometry, royale_beam.status.front, depth, "
                         "eye.x, eye.y);\n", "\t\t\tglow = depth;\n"),
}


@pytest.mark.parametrize("control", EDGE_CONTROLS)
def test_edge_control(control):
    beam = read("port/linux/game/royale_beam.c")
    assert edges(mutated(beam, *EDGE_CONTROLS[control])), f"a fault ({control}) went unseen"
