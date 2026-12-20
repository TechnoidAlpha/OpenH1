"""The pause menu of a multiplayer game on a campaign level, Royale's and Glassed's island (port/linux/game/menu_screen.c's
menu_screen_pause_name): its map has no multiplayer pause screen, so START opened nothing there."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SCREEN = "port/linux/game/menu_screen.c"
TAGS = "port/linux/game/menu_tags.c"
NEGATIVE_CONTROLS = {
    # as it was: the name the map has not
    "opens-nothing": (("name && tag_index == NONE && !campaign &&", "FALSE &&"), "island", "on the island"),
    # the campaign's in its place, which pauses the match
    "campaigns": (("\t\tstand_in = \"pc\\\\screens\\\\pause_live\";\n\t}\n",
                   "\t\tname = SCREEN_CAMPAIGN_PAUSE;\n\t\tstand_in = \"pc\\\\screens\\\\pause_live\";\n\t}\n"), "island",
                  "without its file"),
}


def generated(fault=None):
    source = read(SCREEN).replace("\r\n", "\n")
    line = next(line for line in source.split("\n") if line.startswith("#define SCREEN_CAMPAIGN_PAUSE "))
    code = function(source, "menu_screen_pause_name")
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][0])
    return (("under_test.inc", line + "\n\n" + code + "\n"),)


@pytest.mark.parametrize("case", ["island", "others"])
def test_case(case):
    status, output = run(build("pause_island", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    _, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("pause_island", generated(control)), case)
    assert status == CHECK_FAILED and message in output, output


def test_no_friendly_fire():
    """co-op's rows are not a multiplayer game's there"""
    code = function(read(TAGS).replace("\r\n", "\n"), "menu_tags_pause_rows")
    assert "network_coop_campaign_map() && !game_engine_running()" in code
