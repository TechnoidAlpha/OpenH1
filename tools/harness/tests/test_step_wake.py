"""display.step_in_wait in the host's wait for the display (frame_pacing.h's frame_pacing_step_wake): a wait for the
next frame's start wakes for a step of the game's clock no earlier than the step falls due, as late as the step
frame's whole cost before the start allows, and only where that frame's work beside the step leaves the start in
time."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, mutated, read, run  # noqa: E402

SOURCE = "port/linux/src/frame_pacing.h"
CASES = ["late", "due", "no-room", "none"]

# a fault in the code under test and the case that must catch it
NEGATIVE_CONTROLS = {
    # woken at the step, not as late as the whole cost allows: the step's input read early
    "early": (("\tif (start > whole && wake < start - whole)\n\t\twake = start - whole;\n", ""), "late"),
    # woken whatever the frame's work beside the step: a frame started late
    "no-room": (("\tif (wake + cost >= start)\n\t\treturn 0;\n", ""), "no-room"),
    # woken before the step falls due: the step frame finds no step to run
    "before-due": (("uint64_t wake = due > now ? due : now;", "uint64_t wake = now;"), "due"),
}


def generated(fault=None):
    code = read(SOURCE)
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("step_wake", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("step_wake", generated(fault)), case)
    assert status == CHECK_FAILED, output
