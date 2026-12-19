"""What Glassed's HUD has in the world at a supply pod and at a beacon (port/linux/game/royale_hud.c): a pod's pale arrow with
POD, a beacon's blue target ring, and off the screen the arrow that points the way with the same beside it."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

HUD = "port/linux/game/royale_hud.c"
CASES = ["seen", "off", "none"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # both alike, as they were
    "beacon-arrow": (("ring = hud_find_nav_point_quietly(\"target_blue\");", "ring = royale_hud_nav_index();"), "seen",
                     "a beacon has not the target ring"),
    "beacon-pale": (("ROYALE_HUD_WAYPOINT_ON_SCREEN, GLASSED_MAP_BLUE, NULL);", "ROYALE_HUD_WAYPOINT_ON_SCREEN, GLASSED_MAP_NEXT, NULL);"),
                    "seen", "a beacon in"),
    "pod-blue": (("GLASSED_MAP_NEXT, L\"POD\");", "GLASSED_MAP_BLUE, L\"POD\");"), "seen", "a pod in"),
    "pod-unsaid": (("GLASSED_MAP_NEXT, L\"POD\");", "GLASSED_MAP_NEXT, NULL);"), "seen", "0 words at a pod"),
    "pod-under": (("drawn.y -= half_height + 0.5f * line;", "drawn.y += half_height + 0.5f * line;"), "seen", "not over its arrow"),
    # a beacon behind something as any other waypoint behind something
    "beacon-hidden": (("position, nav_index, waypoint_type, &color,", "position, nav_index, 2, &color,"), "seen",
                      "a beacon has not the target ring"),
    # off the screen: nothing to tell them apart, or drawn off the screen's edge
    "off-no-ring": (("\telse if (drawn_type == ROYALE_HUD_WAYPOINT_OFF_SCREEN)\n\t\thud_render", "\telse if (0)\n\t\thud_render"),
                    "off", "0 rings"),
    "off-outward": (("drawn.x += x / length *", "drawn.x -= x / length *"), "off", "the ring at"),
    "off-on-it": (("(half_height + (word ? 1.5f : 0.75f) * line)", "0.0f"), "off", "the ring at"),
    # a beacon taken by the fire, or in no need of a call
    "beacon-dark": (("if (!royale_beacon_lit(index) || ", "if ("), "seen", "waypoints and"),
    "beacon-always": ((" || !royale_beacon_may_call(player_index)", ""), "none", "beacons with no call"),
    "dead": (("if (royale_hud_living_unit(player_index) == NONE || ", "if ("), "none", "waypoints for the dead"),
    # the HUD asking for neither, and for the pods in Royale
    "beacons-unasked": (("\troyale_hud_draw_beacons(local_player_index, player_index);\n", "\n"), "seen", "1 waypoints and"),
    "pods-unasked": (("\tif (royale_glassed())\n\t\troyale_hud_draw_pods(local_player_index, player_index);\n", "\n"), "seen",
                     "2 waypoints and"),
    "pods-in-royale": (("\tif (royale_glassed())\n\t\troyale_hud_draw_pods(", "\troyale_hud_draw_pods("), "none",
                       "waypoints in Royale"),
    "no-ring-map": (("\tif (ring == NONE)\n\t\tring = royale_hud_nav_index();\n", "\n"), "none", "without the ring"),
}


def generated(fault=None):
    hud = read(HUD)
    code = "\n".join([
        "".join(re.findall(r"^#define GLASSED_MAP_(?:BLUE|NEXT) .*\n", read("port/linux/game/glassed_map.h"), re.M)),
        "".join(re.findall(r"^#define ROYALE_HUD_WAYPOINT_.*\n", hud, re.M)),
        *(function(hud, name) for name in ("royale_hud_draw_spot", "royale_hud_draw_beacons", "royale_hud_draw_pods",
                                              "royale_hud_draw"))])
    return (("generated.inc", mutated(code, *fault) if fault else code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_hud_spots", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_hud_spots", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_hud_spots with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, \
        f"glassed_hud_spots with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"


def test_royale_has_no_beacons():
    """the beacons' own rule is Glassed's alone"""
    assert "if (!royale_glassed() || " in function(read("port/linux/game/royale.c"), "royale_beacon_may_call")
