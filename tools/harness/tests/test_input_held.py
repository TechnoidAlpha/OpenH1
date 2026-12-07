"""The keys and mouse buttons held are the system's own state as the game takes its input (one state; SDL's only where
the system has none), not what SDL's events or state left held (port/linux/src/sdl_platform.c: input_held_take and
the events' parts; the input trace, input_trace.c): a lost release leaves nothing held, a tap counts once, a key down
as the focus comes is ignored until let go of, a scripted run's keys stay, and where the system's state and SDL's
disagree a while the cause ring is written into the trace once, naming the key."""
import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

PLATFORM = "port/linux/src/sdl_platform.c"
CASES = ["lost_release", "press_missed", "session", "lost_release_sdl", "dropped_release", "cause_ring", "load", "tap",
         "focus_regained", "pressed_after_focus", "unfocused", "menu_click", "scripted"]

BEGIN = "/* ---------- the keys and mouse buttons held"
END = "/* (atexit, debug.input_trace) the trace as the game ends */"


def taken():
    """sdl_platform.c's keys and buttons held, whole, and the scripted Return (test_menu_keys)"""
    source = read(PLATFORM)
    code = source[source.index(BEGIN):source.index(END)]
    # (the host's declaration, which the test's fake host defines)
    code = re.sub(r"#ifdef HALO_GUEST\n/\* port/android/guest/runtime/guest_host\.h.*?#endif\n", "", code, flags=re.S)
    return function(source, "test_menu_keys") + "\n" + code


def generated(fault=None):
    code = taken()
    if fault:
        code = mutated(code, *fault)
    return (("input_trace.h", read("port/linux/src/input_trace.h")),
            ("input_trace.inc", read("port/linux/src/input_trace.c").replace('#include "input_trace.h"', "")),
            ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_input_held(case):
    status, output = run(build("input_held", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("fault,case", [
    # SDL's state a vote beside the system's: a release that never reached SDL leaves the key held
    (("int down = (keys[scancode] & key_source) != 0;",
      "int down = (keys[scancode] & (key_source | INPUT_SOURCE_SDL)) != 0;"), "lost_release"),
    (("int down = (keys[scancode] & key_source) != 0;",
      "int down = (keys[scancode] & (key_source | INPUT_SOURCE_SDL)) != 0;"), "session"),
    (("int down = (keys[scancode] & key_source) != 0;",
      "int down = (keys[scancode] & (key_source | INPUT_SOURCE_SDL)) != 0;"), "load"),
    # SDL's state the one read: the press the system holds lost
    (("int down = (keys[scancode] & key_source) != 0;", "int down = (keys[scancode] & INPUT_SOURCE_SDL) != 0;"),
     "press_missed"),
    # the cause ring never written
    (("\tinput_trace_stuck(input, source, sdl_held, held);\n", "\n"), "lost_release"),
    # written at once: a release on its way would write it
    (("SDL_GetTicks() - *since_ms < INPUT_DISAGREE_MS", "0"), "lost_release"),
    # written for every key at once
    (("if (input_causes_written_ms && SDL_GetTicks() - input_causes_written_ms < INPUT_CAUSE_WRITE_MS)", "if (0)"),
     "cause_ring"),
    # debug.drop_key_releases no longer SDL's state held
    (("\t\t\tkeys[scancode] |= INPUT_SOURCE_SDL;\n", "\t\t\t;\n"), "dropped_release"),
    # a press counted only as the take finds it held: a tap inside one reading lost
    (("\t\t\tkeys_pressed[scancode] = 1;\n\t\t\tif (!repeat)", "\t\t\tif (!repeat)"), "tap"),
    # nothing ignored as the focus comes: a key held in another window moves the player
    (("else if (input_focus_came && !keys_ignored[scancode] &&", "else if (0 && !keys_ignored[scancode] &&"),
     "focus_regained"),
    # held without the focus
    (("(unsigned char)(input_state.focused && down && !keys_ignored[scancode])",
      "(unsigned char)(down && !keys_ignored[scancode])"), "unfocused"),
    # the mouse's buttons not ignored as they come back from the menus: the closing click fires
    (("BOOL buttons_came = input_focus_came || (game && !input_buttons_were_game);",
      "BOOL buttons_came = input_focus_came;"), "menu_click"),
])
def test_negative_control(fault, case):
    status, output = run(build("input_held", generated(fault)), case)
    assert status == CHECK_FAILED, output


def test_scripted_input_over_the_take():
    """A scripted run's keys and buttons (test_menu_keys, halo_test_input_pump) are set after the take in each pump,
    so the take does not let them go."""
    pump = function(read(PLATFORM), "platform_pump_events")
    take = pump.index("input_held_read();")
    assert take < pump.index("test_menu_keys();") and take < pump.index("halo_test_input_pump(")


def test_sources_agree_with_the_host():
    """The states' bits are the host's (port/android/host/host_input.h) and the trace's (input_trace.h)."""
    host = dict(re.findall(r"#define HOST_INPUT_(\w+) (\d+)", read("port/android/host/host_input.h")))
    guest = dict(re.findall(r"#define INPUT_SOURCE_(\w+) (\d+)", read("port/linux/src/input_trace.h")))
    assert host and host == guest
