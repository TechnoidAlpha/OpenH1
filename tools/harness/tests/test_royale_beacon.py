"""Glassed's beacons (port/linux/game/royale.c): a squad's call for a Pelican may be held only in play, by an ALIVE
caller whose squadmate is out watching them (not in the gulag), with the squad's one call not spent and the fire not
on the beacon (royale_beacon_call_allowed); a call held to its end spends the squad's call
(royale_beacon_call_done); and the beacons' part of the host's state reads back as written (royale_beacon_write,
royale_beacon_read)."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["allowed", "spent", "wire"]

# a fault, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # no fire check: a beacon the fire has reached still calls
    "no-fire-check": (("&& !spent && lit;", "&& !spent;"), "allowed", "a dark beacon"),
    # the squad's call not spent: a second call works
    "call-not-spent": (("\t*spent = TRUE;\n", ""), "spent", "not spent by a done call"),
    # a mate still in the gulag called for
    "mate-in-gulag": (("mate_state == ROYALE_RULES_SPECTATING &&",
                       "(mate_state == ROYALE_RULES_SPECTATING || mate_state == ROYALE_RULES_GULAG) &&"),
                      "allowed", "a mate in the gulag"),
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
    code = "\n\n".join([enum_with(rules, "ROYALE_RULES_PHASE_PLAY"), enum_with(rules, "ROYALE_RULES_SPECTATING"),
                        structure(royale, "royale_beacon_call"), function(royale, "royale_beacon_call_allowed"),
                        function(royale, "royale_beacon_call_done"), function(royale, "royale_beacon_write"),
                        function(royale, "royale_beacon_read")])
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", limits + code),)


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
