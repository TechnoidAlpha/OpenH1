"""Where a Royale bot takes a player to be (port/linux/game/bots_royale.c's bots_royale_player_position, with the real
object_get_origin): their place in the world, on foot or in a vehicle's seat, so a bot goes to a squadmate who drives
and not to the middle of the island."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["on-foot", "seated", "no-unit"]

# a fault in the function, and the case that must catch it
NEGATIVE_CONTROLS = {
    # (a seated unit's own position: its place in the vehicle, near 0, 0)
    "seat-local": (("object_get_origin(player->unit_index, position);",
                    "*position = object_get(player->unit_index)->object.position;"), "seated"),
}


def generated(fault=None):
    body = function(read("port/linux/game/bots_royale.c"), "bots_royale_player_position")
    if fault:
        body = mutated(body, *fault)
    return (("generated.inc", function(read("source/objects/objects.c"), "object_get_origin") + "\n" + body),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("bots_royale_position", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("bots_royale_position", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"bots_royale_position with a fault ({control}) passed '{case}': the test cannot see it"
