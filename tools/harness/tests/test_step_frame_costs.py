"""Steps when due (source/main/main.c, port/linux/game/step_frame_costs.h, unseen_frames.c's frame_step_wake): in
frames paced by the frames' limit, a step that falls due in a wait runs there, by a frame of its own, from the first
steps on; never before it falls due, and one held back for its input ends by the frame's time. Master from 3ab303f28
on kept the step frame's whole cost apart from its work beside the step, the two equal: no step frame ever ran."""
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

HEADER = "port/linux/game/step_frame_costs.h"
WAKE = "port/linux/game/unseen_frames.c"
CASES = ["room", "small"]

# a fault in the code under test and the case that must catch it
NEGATIVE_CONTROLS = {
    # the old rule: the whole cost no more than the work beside the step (kept apart, let go of alike): no wake ever
    "whole-as-cost": ((HEADER, "return costs->cost + costs->step + STEP_FRAME_MARGIN;",
                       "return costs->cost + STEP_FRAME_MARGIN;"), "small"),
    # the wake not held back by the whole cost: a step frame woken early from a step not yet due
    "not-held-to-due": ((WAKE, "unsigned long long wake = left > 0 ? now + (unsigned long long)left : now;",
                         "unsigned long long wake = now;"), "room"),
}


def generated(fault=None):
    header, wake = read(HEADER), function(read(WAKE), "frame_step_wake")
    if fault:
        where, old, new = fault
        if where == HEADER:
            header = mutated(header, old, new)
        else:
            wake = mutated(wake, old, new)
    return (("under_test.inc", header + "\n" + wake + "\n"),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("step_frame_costs", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("step_frame_costs", generated(fault)), case)
    assert status == CHECK_FAILED, output
