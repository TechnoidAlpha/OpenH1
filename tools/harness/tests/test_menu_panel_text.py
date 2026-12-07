"""A tall panel's text whole and in its lines (menu_screens.c's menu_screen_text, menu_functions.c's
settings_text_wrap, menu_screen_tall.inc's tall_text_breaks): a binding as long as the panel's text, a line break kept
as a line of its own, a help's '|' a line break."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CODE = (("port/linux/src/menu_screens.c", "menu_screen_text"),
        ("port/linux/game/menu_functions.c", "settings_word_fit"),
        ("port/linux/game/menu_functions.c", "settings_text_wrap"),
        ("port/linux/game/menu_screen_tall.inc", "tall_text_breaks"))
CASES = ["long-binding", "breaks", "bars"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # a binding cut at MENU_SCREEN_MAXIMUM_TEXT again
    "binding-cut": ("found[MENU_SCREEN_MAXIMUM_TEXT * 2]", "found[MENU_SCREEN_MAXIMUM_TEXT]", "long-binding"),
    # a break taken as a character of its word
    "break-in-word": ("text[word] != ' ' && text[word] != '\\n'", "text[word] != ' '", "breaks"),
    # a break's line not counted
    "break-uncounted": ("\t\t\tlines++;\n\t\t\ttext += ", "\t\t\ttext += ", "breaks"),
    # the game's \r\n two breaks
    "crlf-twice": ("text[0] == '\\r' && text[1] == '\\n' ? 2 : 1", "1", "breaks"),
    # a help's '|' left as it is
    "bar-kept": ("if (*text == '|')", "if (0)", "bars"),
    # a binding's '|' a line break too
    "binding-broken": ("if (!label || strchr(label, 0x7B))", "if (!label)", "bars"),
}


def generated(fault=None):
    code = "\n\n".join(function(read(path).replace("\r\n", "\n"), name) for path, name in CODE)
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_panel_text", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("menu_panel_text", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
