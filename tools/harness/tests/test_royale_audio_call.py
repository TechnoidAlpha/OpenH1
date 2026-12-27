"""A called beacon's tone in a Glassed game (port/linux/game/royale_audio.c, royale_audio_call_tone_step): one long sound
to a call, started by the call's first pulse and kept by the rest, faded out a little after the pulses stop (a call let
go), never stopped while its call is held or once it has played out, started again by a later call, and ended if the
match's clock goes back under it."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["held-to-the-end", "let-go", "played-out", "two-calls", "two-squads", "clock-back", "silent"]

# the code taken apart, and the case that must catch each fault
NEGATIVE_CONTROLS = {
    # a sound to every pulse, as before
    "sound-every-pulse": (("\t\tif (tone->ringing && playing)\n\t\t\treturn _royale_audio_call_tone_keep;\n", ""),
                          "held-to-the-end"),
    # the pulses do not keep it: ended while the call is held
    "pulse-not-kept": (("\t\ttone->last = now;\n", ""), "held-to-the-end"),
    # never ended: a call let go rings on for the sound's five seconds
    "never-ended": (("\ttone->ringing = FALSE;\n\treturn _royale_audio_call_tone_stop;",
                     "\treturn _royale_audio_call_tone_keep;"), "let-go"),
    # ended at the first tick with no pulse
    "ended-at-once": (("now - tone->last <= ROYALE_AUDIO_CALL_KEEP_TICKS", "now - tone->last <= 0"), "held-to-the-end"),
    # a sound that has played out stopped all the same
    "stopped-when-over": (("\tif (!playing)\n\t{\n\t\ttone->ringing = FALSE;\n\t\treturn _royale_audio_call_tone_keep;"
                           "\n\t}\n", ""), "held-to-the-end"),
    # a tone that has played out never started again
    "not-started-again": (("if (tone->ringing && playing)", "if (tone->ringing)"), "played-out"),
    # kept though the clock went back
    "clock-back-kept": (("now >= tone->last && now - tone->last", "now - tone->last"), "clock-back"),
    # a stop with no tone
    "stop-with-no-tone": (("\tif (!tone->ringing)\n\t\treturn _royale_audio_call_tone_keep;\n", ""), "silent"),
}


def generated(fault=None):
    source = read("port/linux/game/royale_audio.c")
    keep = re.search(r"^#define ROYALE_AUDIO_CALL_KEEP_TICKS .*$", source, re.M).group(0)
    structure = source[source.index("struct royale_audio_call_tone\n{"):]
    structure = structure[:structure.index("};") + 2]
    steps = source[source.index("/* what a tick does with a beacon's tone */"):]
    steps = steps[:steps.index("};") + 2]
    code = function(source, "royale_audio_call_tone_step")
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", "\n".join([keep, structure, steps, code])),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_audio_call", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_audio_call", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"the tone's rule with a fault ({control}) passed '{case}': the test cannot see it"
