"""The real wire state of Glassed's AI (port/linux/game/glassed_ai.c): the fight, the provoked slots and the boss read
back as written, NONE as NONE; a killer in any player slot read; the Hunters' fall by the fire told from any other by what
is sent already; the prize's taking read back; a short buffer, a fight
other than 0 or 1, an unknown bit of the fall's byte, a taking with no prize or before the fall, or a
killer past the players refused, nothing taken."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, function, mutated, read, run  # noqa: E402

CASES = ["round-trip", "killer-slots", "fire-fall", "refused"]

# the code taken apart, and the case that must catch each fault
NEGATIVE_CONTROLS = {
    # the killer bounded by the AI's teams: a player past them cuts every client off
    "killer-team-bound": (("boss[1] > ROYALE_MAXIMUM_PLAYERS)", "boss[1] > GLASSED_AI_TEAM_SLOTS)"), "killer-slots"),
    # the killer read off by one
    "killer-off-by-one": (("boss[1] == 0 ? NONE : (long)boss[1] - 1", "boss[1] == 0 ? NONE : (long)boss[1]"), "round-trip"),
    # a fall that left a prize read as the fire's
    "fire-prize-unasked": (("return down && killer == NONE && prize == NONE;", "return down && killer == NONE;"), "fire-fall"),
    # a unit past the boss's count sent as it stands
    "units-past-count": (("index < glassed_ai.boss_count ? glassed_ai.boss_unit[index] : NONE",
                          "glassed_ai.boss_unit[index]"), "round-trip"),
    # the prize's taking never sent
    "taken-lost": (("glassed_ai.prize_taken ? GLASSED_AI_BOSS_STATE_TAKEN : 0", "FALSE ? GLASSED_AI_BOSS_STATE_TAKEN : 0"),
                   "round-trip"),
    # a taking with no prize, or before the fall, read
    "taken-no-prize": ((" || glassed_ai_read_four(boss + 2) == NONE))", "))"), "refused"),
    "taken-no-fall": (("(!(boss[0] & GLASSED_AI_BOSS_STATE_FELL) || ", "("), "refused"),
    # a short state read
    "short-read": (("if (size < 1 + GLASSED_AI_PROVOKED_BYTES + GLASSED_AI_BOSS_STATE_BYTES || buffer[0] > 1",
                    "if (buffer[0] > 1"), "refused"),
    # NONE written as something else
    "none-lost": (("return bits == 0xFFFFFFFFUL ? NONE : (long)bits;", "return (long)(bits & 0x7FFFFFFFUL);"), "round-trip"),
}


def define(source, name):
    return re.search(r"^#define " + name + r"\b.*$", source, re.M).group(0)


def generated(fault=None):
    source = read("port/linux/game/glassed_ai.c")
    header = "\n".join([
        read("port/linux/game/glassed_ai_rules.h"),
        define(read("port/linux/include/halo_port_limits.h"), "HALO_PORT_MAXIMUM_NETWORK_PLAYERS"),
        define(read("port/linux/game/royale.h"), "ROYALE_MAXIMUM_PLAYERS"),
        define(source, "GLASSED_AI_BOSS_UNITS"),
        define(source, "GLASSED_AI_BOSS_STATE_BYTES"),
        define(source, "GLASSED_AI_BOSS_STATE_FELL"),
        define(source, "GLASSED_AI_BOSS_STATE_TAKEN"),
    ])
    code = "\n".join(function(source, name) for name in ["glassed_ai_write_four", "glassed_ai_read_four",
                                                         "glassed_ai_write_network_state", "glassed_ai_read_network_state"])
    code += "\n" + function(read("port/linux/game/glassed_ai_rules.c"), "glassed_ai_boss_fire_took")
    if fault:
        code = mutated(code, *fault)
    return (("under_test_header.inc", header), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_ai_state", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_ai_state", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_ai_state with a fault ({control}) passed '{case}': the test cannot see it"
