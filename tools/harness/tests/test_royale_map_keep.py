"""The real rule keeping Royale's players on the island (port/linux/game/royale_map.c's royale_map_keep_point): out of
a blocked entrance by its nearest side, back to the last point inside from out of bounds or the sea; and Glassed's
sealed door's (royale_map_near_door): its line for a player standing in the world within reach outside a glowing side,
at a height inside the box, or inside it, and for no one else; held 2 s, never in the gulag, watching or out
(royale_map_door_line_holds); told only to the machine's own players (royale_map_local_player)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run  # noqa: E402

CASES = ["blocked", "bounds", "door", "door-line", "door-local"]

# a fault in the rule, and the case that must catch it
NEGATIVE_CONTROLS = {
    "pushed-out-the-far-side": (("point->y = bounds->minimum.y - ROYALE_MAP_PUSH_MARGIN;",
                                 "point->y = bounds->maximum.y + ROYALE_MAP_PUSH_MARGIN;"), "blocked"),
    "sea-not-checked": (("point->z > bounds->minimum.z - margin && ", ""), "bounds"),
    # (the sealed door's line) shown to a gulag fighter, far from the door, inside the box's span but below its floor
    "door-line-to-gulag": (("if ((state != ROYALE_PLAYER_ALIVE && state != ROYALE_PLAYER_DOWNED) || !sides ||",
                            "if (!sides ||"), "door", "a gulag fighter told"),
    "door-line-far": (("point->x - box->maximum.x <= ROYALE_MAP_DOOR_REACH)", "TRUE)"), "door",
                      "a player 1 east of the door told"),
    "door-line-below": (("point->z < box->minimum.z || point->z > box->maximum.z)", "point->z > box->maximum.z)"),
                        "door", "a player under the box told"),
    # the line on a side not glowing
    "door-line-any-side": (("(along_x && TEST_FLAG(sides, ROYALE_SIDE_SOUTH) && ", "(along_x && "), "door",
                           "a player at the south side, not glowing, told"),
    # (the line held) in the gulag, watching or out; past its 2 s; for a player never at the door
    "door-line-held-in-gulag": (("door_tick != NONE && (state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED) &&",
                                 "door_tick != NONE &&"), "door-line", "a gulag fighter's line held"),
    "door-line-held-longer": (("now - door_tick <= hold_ticks;", "now - door_tick <= 2 * hold_ticks;"), "door-line",
                              "the line held past 2 s"),
    "door-line-never-there": (("return door_tick != NONE && ", "return "), "door-line",
                              "a player never at the door told"),
    # (the line's machine) another machine's player told
    "door-line-any-machine": (("if (local_players[local] == player_index)", "if (local_players[local] != NONE)"),
                              "door-local", "another machine's player told"),
}


def generated(fault=None):
    source = read("port/linux/game/royale_map.c")
    royale = read("port/linux/game/royale.h")
    reach = re.search(r"^#define ROYALE_MAP_DOOR_REACH .*$", source, re.M).group(0)
    body = "\n\n".join([enum_with(source, "_royale_map_kept_inside"),
                        function(source, "royale_map_inside"), function(source, "royale_map_push_out"),
                        function(source, "royale_map_keep_point"), reach, enum_with(royale, "ROYALE_SIDE_NORTH = 0"),
                        enum_with(royale, "ROYALE_PLAYER_NONE = -1"), function(source, "royale_map_near_door"),
                        function(source, "royale_map_door_line_holds"), function(source, "royale_map_local_player")])
    if fault:
        body = mutated(body, *fault)
    return (("generated.inc", body),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_map_keep", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, *message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_map_keep", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_map_keep with a fault ({control}) passed '{case}': the test cannot see it"
    assert not message or message[0] in output, \
        f"royale_map_keep with a fault ({control}) failed '{case}' at another check than {message[0]!r}:\n{output}"
