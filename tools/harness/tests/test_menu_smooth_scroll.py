"""GOAT H1's menus' smooth scrolling setting (display.menu_smooth_scroll), as pre-PR af62ba7bd's: on by default, its
row in GOAT Settings, and off moves GOAT Settings' list (goat_settings.inc's menu_scroll_tick) and a table's tabs
(menu_screen_tall.inc's tall_tabs_glide) at once."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import mutated, read  # noqa: E402

SOURCES = {
    "config": "port/linux/src/port_config.c",
    "row": "port/assets/menus/model/settings.xml",
    "list": "port/linux/game/goat_settings.inc",
    "tabs": "port/linux/game/menu_screen_tall.inc",
}
CASES = list(SOURCES)

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # off by default
    "default-off": ('"display.menu_smooth_scroll", _config_boolean, "true"',
                    '"display.menu_smooth_scroll", _config_boolean, "false"', "config"),
    # no row to set it
    "no-row": ('setting="display.menu_smooth_scroll"', 'setting="display.menu_smooth_scrolls"', "row"),
    # the list glides when it is off
    "list-glides": ('!config_boolean("display.menu_smooth_scroll")', "FALSE", "list"),
    # the tabs glide when it is off
    "tabs-glide": ('tall->tab_glide_at && config_boolean("display.menu_smooth_scroll") ?', "tall->tab_glide_at ?",
                   "tabs"),
}


def holds(case, source):
    if case == "config":
        return re.search(r'"display\.menu_smooth_scroll", _config_boolean, "true"', source) is not None
    if case == "row":
        return re.search(r'<row key="menu_smooth_scroll" kind="choice" setting="display\.menu_smooth_scroll"',
                         source) is not None
    if case == "list":
        return re.search(r'menu_scroll_tick\(&goat_scroll, view->elapsed, !config_boolean\("display\.'
                         r'menu_smooth_scroll"\)\)', source) is not None
    # the tabs: at once (-1) unless it is on
    glide = source[source.index("tall->tab_glide = tall_tabs_glide("):]
    glide = glide[:glide.index(";")]
    return re.search(r'config_boolean\("display\.menu_smooth_scroll"\) \?[^:]*: -1\)$', glide) is not None


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    assert holds(case, read(SOURCES[case])), case


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    old, new, case = NEGATIVE_CONTROLS[control]
    assert not holds(case, mutated(read(SOURCES[case]), old, new)), \
        f"the code with a fault ({control}) passed '{case}': the test cannot see it"
