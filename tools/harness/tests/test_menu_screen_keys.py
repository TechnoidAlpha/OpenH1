"""A tall screen of the keyboard's own keys (<screen keys="extended">): while it is the top screen and nothing is
typed, Tab, Page Up, Page Down, Home and End (with Ctrl or Shift) and Ctrl+1 to 9 reach the game as keystrokes
(xinput_sdl.c's menu_keys_keystroke) and Tab is not Y; the screen reads them each frame before its tabs and rows
(menu_screen_tall.inc's tall_keys_poll), with input_xbox.c's modifier bits, and moves the focus with menu_nav.c
(test_menu_nav.py)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

INPUTS = "port/linux/src/xinput_sdl.c"
TALL = "port/linux/game/menu_screen_tall.inc"
CASES = ["keystrokes", "names", "x-key"]

# a fault in the code, the code it is in, and the case that must catch it
NEGATIVE_CONTROLS = {
    # Alt+Tab passed to the game too
    "alt-passed": ("inputs", ("if (keystroke->flags & XINPUT_DEBUG_KEYSTROKE_FLAG_ALT)", "if (0)"), "keystrokes"),
    # a digit passed without Ctrl: typed into nothing, and a tab chosen
    "digit-without-ctrl": ("inputs", ("&& (keystroke->flags & XINPUT_DEBUG_KEYSTROKE_FLAG_CTRL) != 0", ""),
                           "keystrokes"),
    # the arrows (the controller's D-pad) passed as keystrokes
    "arrows-passed": ("inputs", ("key <= 0x24 /* home */", "key <= 0x28"), "keystrokes"),
    # E pressing X on a screen of the keyboard's own keys too: it resets the focused row as it changes tab
    "e-clash": ("inputs", ("\tif (menu_keys)\n\t\treturn FALSE;\n", ""), "x-key"),
    # Delete not X on such a screen: its RESET has no key
    "no-delete": ("inputs", ("if (k[SDL_SCANCODE_DELETE])", "if (!menu_keys && k[SDL_SCANCODE_DELETE])"), "x-key"),
    # E not X off such a screen: Load Game's delete gone
    "no-e": ("inputs", ("k[SDL_SCANCODE_TAB] != 0 : k[SDL_SCANCODE_E] != 0", "k[SDL_SCANCODE_TAB] != 0 : 0"), "x-key"),
    # 9 named as the last tab's off by one
    "digits-off-by-one": ("tall", ("MENU_NAV_KEY_DIGIT_1 + (key_code - _key_1)", "MENU_NAV_KEY_DIGIT_1 + (key_code - _key_0)"),
                          "names"),
}


def generated(fault=None):
    inputs = function(read(INPUTS), "menu_keys_keystroke") + "\n\n" + function(read(INPUTS), "keyboard_x_pressed")
    tall = function(read(TALL), "tall_nav_key")
    if fault:
        where, change, _ = NEGATIVE_CONTROLS[fault]
        if where == "inputs":
            inputs = mutated(inputs, *change)
        else:
            tall = mutated(tall, *change)
    config = "typedef unsigned char BYTE;\ntypedef char CHAR;\ntypedef int BOOL;\n"
    config += "enum {SDL_SCANCODE_E = 8, SDL_SCANCODE_TAB = 43, SDL_SCANCODE_DELETE = 76};\n"
    config += "\n".join(re.findall(r"^#define XINPUT_DEBUG_KEYSTROKE_FLAG_\w+ [^\n]+", read("port/include/xdk/xdk_xkbd.h"),
                                   re.M)) + "\n"
    config += structure(read("port/linux/src/sdl_platform.h"), "platform_keystroke") + "\n"
    config += enum_with(read("source/input/input.h"), "_key_tab") + "\n"
    config += read("port/linux/game/menu_nav.h") + "\n"
    return (("config.inc", config), ("under_test.inc", inputs + "\n\n" + tall + "\n"))


def test_x_prompt_del():
    """the X prompt on a screen of the keyboard's own keys is Del, its key there; and its negative control"""
    rule = '"Tab" : halo_keyboard_menu_keys_active() ? "Del" : "E"'
    widget = function(read("source/interface/ui_widget.c"), "ui_widget_port_menu_key")
    assert rule in widget
    assert rule not in mutated(widget, rule, '"Tab" : "E"')


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_screen_keys", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    status, output = run(build("menu_screen_keys", generated(control)), NEGATIVE_CONTROLS[control][2])
    assert status == CHECK_FAILED, f"{control} was not caught: {output}"
