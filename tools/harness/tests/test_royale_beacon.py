"""Glassed's beacons (port/linux/game/royale.c): a squad's call for a Pelican may be held only in play, by an ALIVE
caller whose squadmate is out watching them (not in the gulag), with the squad's one call not spent and the fire not
on the beacon (royale_beacon_call_allowed); a call held to its end spends the squad's call
(royale_beacon_call_done); a player out is told they can be called back while a squadmate on the island, or on the way
to it, has the call and a beacon is lit (royale_beacon_return_open); and the beacons' part of the host's state reads back as written (royale_beacon_write,
royale_beacon_read), and one held call is read by its index (royale_beacon_call_get)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["allowed", "spent", "return", "wire", "call-get"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # no fire check: a beacon the fire has reached still calls
    "no-fire-check": (("mate_state == ROYALE_RULES_SPECTATING && !spent && lit;", "mate_state == ROYALE_RULES_SPECTATING && !spent;"), "allowed", "a dark beacon"),
    # the squad's call not spent: a second call works
    "call-not-spent": (("\t*spent = TRUE;\n", ""), "spent", "not spent by a done call"),
    # a mate still in the gulag called for
    "mate-in-gulag": (("mate_state == ROYALE_RULES_SPECTATING &&",
                       "(mate_state == ROYALE_RULES_SPECTATING || mate_state == ROYALE_RULES_GULAG) &&"),
                      "allowed", "a mate in the gulag"),
    # told of a call with the beacons all dark, with it spent, or with the mate in the gulag or out; not with them falling
    "return-dark": (("mate_state == ROYALE_RULES_FALLING) && !spent && lit;",
                     "mate_state == ROYALE_RULES_FALLING) && !spent;"), "return", "no beacon lit"),
    "return-spent": (("mate_state == ROYALE_RULES_FALLING) && !spent && lit;",
                      "mate_state == ROYALE_RULES_FALLING) && lit;"), "return", "the call spent"),
    "return-any-mate": (("state == ROYALE_RULES_SPECTATING && (mate_state == ROYALE_RULES_ALIVE ||",
                         "state == ROYALE_RULES_SPECTATING && (mate_state != ROYALE_RULES_ALIVE ||"), "return", "mate in state"),
    "return-mate-falling": ((" || mate_state == ROYALE_RULES_FALLING) &&", ") &&"), "return", "mate in state"),
    # an empty call read as one held
    "get-empty": (("|| royale.calls[index].slot == NONE)\n\t\treturn FALSE;", ")\n\t\treturn FALSE;"), "call-get",
                  "an empty call read"),
    # the spent calls lost on the way (a client passing over them)
    "spent-dropped": (("spent[index] = index < squad_count &&", "spent[index] = FALSE &&"), "wire",
                      "spent call read as"),
}


def generated(fault=None):
    royale = read("port/linux/game/royale.c")
    rules = read("port/linux/game/royale_rules.h")
    header = read("port/linux/game/royale.h")
    limits = "".join(f"#define {name} {constant(source, name)}\n" for name, source in (
        ("ROYALE_RULES_MAXIMUM_SLOTS", rules), ("ROYALE_RULES_MAXIMUM_SQUADS", rules),
        ("ROYALE_GLASSED_MAXIMUM_BEACONS", header), ("ROYALE_BEACON_MAXIMUM_CALLS", royale)))
    head = limits + structure(royale, "royale_beacon_call") + "\n"
    code = "\n\n".join([enum_with(rules, "ROYALE_RULES_PHASE_PLAY"), enum_with(rules, "ROYALE_RULES_SPECTATING"),
                        function(royale, "royale_beacon_call_get"), function(royale, "royale_beacon_call_allowed"),
                        function(royale, "royale_beacon_return_open"),
                        function(royale, "royale_beacon_call_done"), function(royale, "royale_beacon_write"),
                        function(royale, "royale_beacon_read")])
    if fault:
        code = mutated(code, *fault)
    return (("under_test_header.inc", head), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_beacon", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_beacon", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_beacon with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_beacon with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
