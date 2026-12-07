"""The speaker a subtitle names from its sound's tag (port/linux/game/subtitles.c's subtitles_speaker): b30's sarge2
a sergeant, not Johnson (#1771); b40's unnamed sergeant SERGEANT; a name with a space its first word's (#1773); a cutscene's cor_01 its first word's."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["sarge2", "johnson", "level", "spaces", "cutscenes", "others"]

# a fault in the code, the function it is in, and the case that must catch it
NEGATIVE_CONTROLS = {
    # (the digits dropped before the table is asked: sarge2 read as sarge)
    "digits-first": (("if ((speaker = subtitles_speaker_entry(level, word)) != NULL)", "if (0)"),
                     "subtitles_speaker_word", "sarge2"),
    # (a level's entry in every level)
    "every-level": (("if (!subtitles_speakers[index].level ||", "if (1 ||"), "subtitles_speaker_entry", "johnson"),
    # (no level read)
    "no-level": (("level[folder + length == name - 1 ? length : 0] = 0;", "level[0] = 0;"), "subtitles_speaker",
                 "level"),
    # (a name with a space whole)
    "whole-name": (("text[length] && text[length] != ' ' &&", "text[length] &&"), "subtitles_speaker_word", "spaces"),
    # (a cutscene's name by its number alone)
    "number-only": (("if (!speaker && number && ending != name)", "if (0)"), "subtitles_speaker", "cutscenes"),
}


def table(source):
    """subtitles_speakers, with its anonymous structure"""
    match = re.search(r"^static struct\n\{[^}]*\} const subtitles_speakers\[\] =\n\{.*?^\};", source, re.M | re.S)
    if not match:
        raise LookupError("subtitles_speakers")
    return match.group(0)


def generated(fault=None, faulty_function=None):
    source = read("port/linux/game/subtitles.c")
    text = table(source) + "\n"
    for name in ("subtitles_speaker_entry", "subtitles_speaker_word", "subtitles_speaker"):
        code = function(source, name)
        if fault and name == faulty_function:
            code = mutated(code, *fault)
        text += code + "\n"
    return (("under_test.inc", text),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("subtitles_speaker", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, faulty_function, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("subtitles_speaker", generated(fault, faulty_function)), case)
    assert status == CHECK_FAILED, f"the code with a fault ({control}) passed '{case}': the test cannot see it"
