"""The real seats of a vehicle between squad-mates in Glassed (units.c's unit_can_enter_seat, vehicle_hijack.c's offer,
royale.c's royale_glassed_mates): each player there has a team of their own, so the teams alone call a mate an enemy.
A mate takes any free seat of the vehicle and is never offered the hijack of their mate's; an enemy aboard still keeps
the free seats from them and is still hijacked, and hijacks; two players with no squad are no mates; and every other
mode's answers are the teams'."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["mate-seat", "mate-hijack", "enemy", "mixed", "no-squad", "other-modes"]

# the code taken apart, and the case that must catch each fault
NEGATIVE_CONTROLS = {
    # a mate's vehicle refused, as before
    "seat-unasked": ((" &&\n\t\t\t\t!royale_glassed_mates(\n\t\t\t\t\tunit->unit.player_index,\n"
                      "\t\t\t\t\tchild_unit->unit.player_index))", ")"), "mate-seat"),
    # a mate thrown out of their own Warthog, as before
    "hijack-unasked": ((" &&\n\t\t!royale_glassed_mates(unit->unit.player_index, rider->unit.player_index);", ";"),
                       "mate-hijack"),
    # everyone in a squad a mate: no enemy hijacked
    "everyone-a-mate": (("squad == royale_squad_of(other_index)", "TRUE"), "enemy"),
    # two players with no squad taken for a squad
    "none-is-a-squad": (("squad != NONE && ", ""), "no-squad"),
    # the squads asked in Royale too
    "any-mode": (("royale_glassed() ? royale_squad_of(player_index) : NONE", "royale_squad_of(player_index)"),
                 "other-modes"),
}


def generated(fault=None):
    header = read("port/linux/game/vehicle_hijack.h")
    config = "\n".join([
        enum_with(header, "_vehicle_hijack_kind_none"),
        enum_with(header, "_vehicle_hijack_seat_driver"),
        "".join(re.findall(r"^#define VEHICLE_HIJACK_\w+ [^\n]*\n", header, re.M)),
        structure(header, "vehicle_hijack_seat_facts"),
    ]) + "\n"
    hijack = read("port/linux/game/vehicle_hijack.c")
    code = "\n".join([
        function(read("port/linux/game/royale.c"), "royale_glassed_mates"),
        function(read("source/units/units.c"), "unit_can_enter_seat"),
        function(hijack, "vehicle_hijack_seat_allowed"),
        function(hijack, "vehicle_hijack_seat_offered_to_unit"),
    ])
    if fault:
        code = mutated(code, *fault)
    return (("config.inc", config), ("under_test.inc", code + "\n"))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_seats", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_seats", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_seats with a fault ({control}) passed '{case}': the test cannot see it"
