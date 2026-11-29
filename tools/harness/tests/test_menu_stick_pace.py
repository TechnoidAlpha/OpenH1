"""A held stick's and ui_widget.c's own screens' held D-pad pace (event_manager.c's event_manager_port_stick_pace,
ui_widget.c's ui_widget_port_dpad_wait): with GOAT H1's menus off, as by default, the stock rule and the
retail 250 ms; on, the two-stage repeat of input.menu_repeat_delay and _speed, and no threshold floods."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, function, mutated, read, run  # noqa: E402

CASES = ["stock_by_default", "goat_pace", "no_floods"]

CONTROLS = [
    # the new pace with GOAT H1's menus off
    ("\tif (!menu_repeat_milliseconds(&first, &every))\n\t\treturn -1;\n", "\tmenu_repeat_milliseconds(&first, &every);\n", "stock_by_default"),
    # the D-pad's stock wait lost
    ("\treturn DPAD_EVENT_REPEAT_MILLISECONDS;\n", "\treturn 100;\n", "stock_by_default"),
    # no first delay
    ("(repeats ? every : first)", "every", "goat_pace"),
    # each way change posted at once (the floods back)
    (": every))\n\t\treturn 0;", ": 0))\n\t\treturn 0;", "no_floods"),
    # a turn posted at once
    ("\tif (!last)\n\t\treturn 1;\n", "\tif (!last || direction != last)\n\t\treturn 1;\n", "no_floods"),
]

EVENTS = "source/interface/event_manager.c"
WIDGET = "source/interface/ui_widget.c"
STOCK_RULE = "else if (paced < 0 && !((ABS(x) >= STICK_EVENT_THRESHOLD &&"


def generated(fault=None):
    events, widget = read(EVENTS), read(WIDGET)
    code = f"#define STICK_EVENT_THRESHOLD {constant(events, 'STICK_EVENT_THRESHOLD')}\n"
    code += f"#define DPAD_EVENT_REPEAT_MILLISECONDS {constant(widget, 'DPAD_EVENT_REPEAT_MILLISECONDS')}\n"
    code += function(read("port/linux/src/port_config.c"), "menu_repeat_milliseconds") + "\n"
    code += "static unsigned long event_manager_port_stick_times[NUMBER_OF_GAMEPAD_STICKS][MAXIMUM_GAMEPADS];\n"
    code += "static long event_manager_port_stick_repeats[NUMBER_OF_GAMEPAD_STICKS][MAXIMUM_GAMEPADS];\n"
    code += "static int event_manager_port_stick_directions[NUMBER_OF_GAMEPAD_STICKS][MAXIMUM_GAMEPADS];\n"
    for name in ("stick_event_direction", "stick_event_pace", "event_manager_port_stick_pace",
                 "event_manager_port_stick_centred"):
        code += function(events, name) + "\n"
    code += function(widget, "ui_widget_port_dpad_wait") + "\n"
    code = code.replace("\r\n", "\n")
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


def test_stock_rule_kept_and_called():
    events = read(EVENTS).replace("\r\n", "\n")
    queue = function(events, "queue_event")
    assert queue.count(STOCK_RULE) == 2
    assert queue.count("event_manager_port_stick_centred(") == 2
    assert function(events, "event_manager_update").count("event_manager_port_stick_centred(") == 2
    assert constant(events, "STICK_EVENT_REPEAT_MILLISECONDS") == 250
    body = function(read(WIDGET).replace("\r\n", "\n"), "widget_instance_process_one_event_recursive")
    assert "ui_widget_port_dpad_wait(ui_widget_port_dpad_repeats[event->controller_index]" in body


@pytest.mark.parametrize("case", CASES)
def test_menu_stick_pace(case):
    status, output = run(build("menu_stick_pace", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("before,after,case", CONTROLS)
def test_menu_stick_pace_negative_control(before, after, case):
    status, output = run(build("menu_stick_pace", generated((before, after))), case)
    assert status == CHECK_FAILED, output
