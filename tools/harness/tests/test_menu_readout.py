"""The menu readout model formats every setting consistently and keeps typed and stepped values bounded."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/menu_readout.c"
HEADER = "port/linux/game/menu_readout.h"
CASES = ["decimals", "format", "typed", "message", "step", "input", "layout"]
FUNCTIONS = ("menu_readout_space", "menu_readout_round", "menu_readout_power10", "menu_readout_equal", "menu_readout_put",
             "menu_readout_start", "menu_readout_decimals", "menu_readout_word", "menu_readout_format", "menu_readout_skip",
             "menu_readout_number", "menu_readout_factor", "menu_readout_term", "menu_readout_expression", "menu_readout_same_word",
             "menu_readout_typed", "menu_readout_message", "menu_readout_step", "menu_readout_wheel_takes", "menu_readout_keypad",
             "menu_readout_codepoint", "menu_readout_digit_width", "menu_readout_width", "menu_readout_place", "menu_readout_widest")

NEGATIVE_CONTROLS = {
    "wrong-decimals": (("return MENU_READOUT_MOST_DECIMALS;", "return 0;"), "decimals"),
    "drop-nbsp": (("\"\\302\\240\"", "\" \""), "format"),
    "accept-exponents": (("else return MENU_READOUT_INVALID;", "else parser.at += strlen(parser.at);"), "typed"),
    "hide-correction": (("return MENU_READOUT_CORRECTED;", "return MENU_READOUT_OK;"), "typed"),
    "write-past-cut": (("			*at = size;\n", "			(void)0;\n"), "format"),
    "wrap-end": (("if (target > most) target = most;", "if (target > most) target = least;"), "step"),
    "whole-fine": (("if (whole && scaled < 1.0) scaled = 1.0;", "if (0) scaled = 1.0;"), "step"),
    "wheel-anywhere": (("return row_focused && cursor_on_row;", "return row_focused || cursor_on_row;"), "input"),
    "digit-cells": (("width += code >= '0' && code <= '9' ? digit : advance(data, code);", "width += code >= '0' && code <= '9' ? digit * 0.0f + advance(data, code) : advance(data, code);"), "layout"),
    "digit-centre": (("x[count] = at + (digit - width) * 0.5f;", "x[count] = at;"), "layout"),
}


def generated(fault=None):
    source = read(SOURCE)
    header = read(HEADER)
    prelude = "struct menu_readout_parser { char const *at; int depth; };\nstatic int menu_readout_expression(struct menu_readout_parser *parser, double *value);\n"
    code = header + "\n\n" + prelude + "\n\n".join(function(source, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("menu_readout", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("menu_readout", generated(fault)), case)
    assert status == CHECK_FAILED, "the code with a fault (%s) passed '%s': %s" % (control, case, output)
