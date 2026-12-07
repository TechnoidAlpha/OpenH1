"""A greyed-out GOAT Settings row's reason (port/linux/game/goat_settings.inc's goat_state_reason): a term of the
game's state gives its sentence (displays: "Only one display is connected."), "!" its other; other terms none."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

SOURCE = "port/linux/game/goat_settings.inc"
CASES = ["needs", "without", "none", "value"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # "!" ignored: the sentence of what it needs
    "not-ignored": ("return not ? terms[index].without : terms[index].with;", "return terms[index].with;", "without"),
    # a term's start matched (strncmp alone)
    "prefix": ("strlen(terms[index].term) == length && ", "", "none"),
    # the wrong sentence: "without" for a term with no "!"
    "swapped": ("return not ? terms[index].without : terms[index].with;",
                "return not ? terms[index].with : terms[index].without;", "needs"),
    # a value term's "!" ignored (P42)
    "value-not-ignored": ('not ? "Not with" : "Only with"', '"Only with"', "value"),
    # true left as the setting's word, not ON
    "value-true-raw": ('!strcmp(word, "true") ? "ON" : ', "", "value"),
    # a word that starts as true taken as true
    "value-true-prefix": ('!strcmp(word, "true")', '!strncmp(word, "true", 4)', "value"),
    # SUBTITLES dimmed with no reason (P42 (d))
    "no-subtitles-reason": ('{ "mcc_subtitles", "Only with MCC\'s subtitles found.", "Not with MCC\'s subtitles found." },',
                            "", "needs"),
}


def generated(fault=None):
    code = "\n\n".join(function(read(SOURCE), name) for name in ("goat_state_reason", "goat_value_reason"))
    if fault:
        code = mutated(code, *NEGATIVE_CONTROLS[fault][:2])
    return (("under_test.inc", code + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("goat_state_reason", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("goat_state_reason", generated(control)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"

# a help note saying why a row is dimmed repeats the reason the GOAT help now starts with, and the
# generated menus come from tools/port_settings.py: no note there may say it again
SETTINGS_SOURCE = "tools/port_settings.py"
DIMMED_NOTE = "|Dimmed while"


def dimmed_notes(text):
    joined = re.sub(r'"\s*\n\s*"', "", text)
    return [m.start() for m in re.finditer(re.escape(DIMMED_NOTE), joined)]


def test_no_dimmed_note_in_the_source():
    assert dimmed_notes(read(SETTINGS_SOURCE)) == [], "a help note restates a dimmed row's reason"


# LOW LATENCY paces frames to VSync's refresh: GOAT Settings dims it while VSync is off, its reason "Only with
# VSYNC ON." from the term (P42); the stock screen keeps it lit
LOW_LATENCY = '"low_latency": "vsync=true !goat_menus",'


def row_enabled(text):
    start = text.index("SETTINGS_ROW_ENABLED = {")
    return text[start:text.index("\n}", start)]


def test_low_latency_needs_vsync():
    assert LOW_LATENCY in row_enabled(read(SETTINGS_SOURCE)), "LOW LATENCY is lit with VSync off"


def test_negative_control_low_latency():
    faulty = read(SETTINGS_SOURCE).replace("    " + LOW_LATENCY + "\n", "").replace("    " + LOW_LATENCY + "\r\n", "")
    assert faulty != read(SETTINGS_SOURCE), "the condition moved: the control no longer removes it"
    assert LOW_LATENCY not in row_enabled(faulty), "the row without its condition passed: the test cannot see it"


def test_negative_control_dimmed_note():
    faulty = read(SETTINGS_SOURCE).replace('the main one.", "computer"),',
                                           'the main one.|Dimmed while only one "\n             "display is connected.", "computer"),')
    assert faulty != read(SETTINGS_SOURCE), "the DISPLAY row's help moved: the control no longer injects the note"
    assert dimmed_notes(faulty), "the old DISPLAY note passed: the test cannot see it"
