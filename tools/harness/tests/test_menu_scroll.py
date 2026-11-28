"""The menu scroll model keeps keyboard focus bounded, keeps pointer focus under the cursor, and supports smooth
scrolling, scrollbar dragging, key repeat, slider dragging, and typed numeric values."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_scroll.c"
HEADER = "port/linux/game/menu_scroll.h"
CASES = ["nowrap", "disabled", "wheel", "hover", "entered", "slop", "reveal", "ease", "thumb", "repeat", "slider", "typed"]
FUNCTIONS = ("menu_scroll_clamp", "menu_scroll_can_take", "menu_scroll_focus_hover", "menu_scroll_init",
             "menu_scroll_most", "menu_scroll_to", "menu_scroll_resize", "menu_scroll_wheel", "menu_scroll_tick",
             "menu_scroll_reveal", "menu_scroll_step", "menu_scroll_row_at", "menu_scroll_first", "menu_scroll_shift",
             "menu_scroll_pointer", "menu_scroll_device", "menu_scroll_after_scroll", "menu_scroll_thumb",
             "menu_scroll_thumb_drag", "menu_repeat_fire", "menu_slider_press", "menu_slider_thousandths",
             "menu_slider_release", "menu_typed_number")

NEGATIVE_CONTROLS = {
    "wrap": (("row = direction > 0 ? (short)(s->count - 1) : 0;", "row = direction > 0 ? 0 : (short)(s->count - 1);"), "nowrap"),
    "wheel-focus": (("menu_scroll_to(s, s->target + notches * rows_per_notch * s->step);", "s->chosen = 0;\n\tmenu_scroll_to(s, s->target + notches * rows_per_notch * s->step);"), "wheel"),
    "no-hover-refresh": (("s->hover = menu_scroll_row_at(s, s->pointer_y);", "s->hover = MENU_SCROLL_NONE;"), "hover"),
    # entered on every pointer move over a row (the hover's sound repeating)
    "entered-every-move": (("if (s->hover != s->hover_was)", "if (1)"), "entered"),
    "no-slop": (("dx * dx + dy * dy < MENU_SCROLL_POINTER_SLOP * MENU_SCROLL_POINTER_SLOP", "dx * dx + dy * dy < 0"), "slop"),
    "no-ease": (("amount = 1.0f - (float)exp(-(double)elapsed_ms / (double)MENU_SCROLL_EASE_MS);", "amount = 2.0f;"), "ease"),
    "reveal-top": (("menu_scroll_to(s, bottom - s->view);", "menu_scroll_to(s, top);"), "reveal"),
    "thumb-target": (("s->target = s->offset;", "s->target = 0.0f;"), "thumb"),
    "repeat-delay": (("now_ms - r->down_at >= MENU_REPEAT_DELAY_MS", "now_ms - r->down_at >= 0"), "repeat"),
    "slider-double": (("return MENU_SLIDER_DOUBLE;", "return MENU_SLIDER_GRAB;"), "slider"),
    "typed-junk": (("if (!digits)\n\t\treturn 0;", "if (!digits)\n\t\tdigits = 1;"), "typed"),
}


def generated(fault=None):
    source = read(SOURCE)
    header = read(HEADER)
    code = header + "\n\n" + "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_scroll", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("menu_scroll", generated(fault)), case)
    assert status == CHECK_FAILED, "the code with a fault (%s) passed '%s': %s" % (control, case, output)
