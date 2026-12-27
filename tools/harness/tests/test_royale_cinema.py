"""Royale's victory screen (port/linux/game/royale_cinema.c): the orbit about the winner, then the carnage report. A
Glassed winner with no unit, who waits in the gulag's line, has the screen too, about where they last stood; Royale's
goes to the report, as it did."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run  # noqa: E402

CASES = ["winner-in-line", "winner-living", "winner-killed", "other-squad", "draw", "none-left", "never-seen", "royale"]

# the faults, the case that must catch them, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # a winner with no unit has no screen
    "no-fallback": ((("\tif (royale_winning_squad() != NONE)\n"
                      "\t\treturn cinema_squad_last_focus(royale_winning_squad(), focus);\n", "\n"),), "winner-in-line",
                    "the winner in the gulag's line: no victory screen"),
    # Royale given it too
    "royale-too": ((("\tif (!royale_glassed())\n\t\treturn FALSE;\n", "\n"),
                    ("if (!royale_active() || !royale_glassed())\n", "if (!royale_active())\n")), "royale",
                   "Royale's winner with no unit"),
    # the orbit about another squad's
    "wrong-squad": ((("cinema_squad_last_focus(royale_winning_squad(), focus)", "cinema_squad_last_focus(0, focus)"),),
                    "other-squad", "other squads seen since: the orbit is about (50, 0, 0)"),
}


def generated(faults=()):
    royale = read("port/linux/game/royale.h")
    cinema = read("port/linux/game/royale_cinema.c")
    players = constant(royale + read("port/linux/include/halo_port_limits.h"), "ROYALE_MAXIMUM_PLAYERS")
    rules = "\n".join([
        f"#define ROYALE_MAXIMUM_PLAYERS {players}", f"#define ROYALE_SQUAD_SIZE {constant(royale, 'ROYALE_SQUAD_SIZE')}",
        enum_with(royale, "ROYALE_PHASE_NONE = -1"), enum_with(royale, "ROYALE_PLAYER_NONE = -1"),
        *re.findall(r"^#define CINEMA_(?:FLYOVER|ORBIT)_SECONDS .*$", cinema, re.M), enum_with(cinema, "CINEMA_NONE = 0")])
    # (the last places kept, every focus and the mode)
    start = cinema.index("static struct\n{\n\tstruct royale_map_config const *config;")
    code = cinema[start:cinema.index("static real cinema_smooth(")] + function(cinema, "royale_cinema_tick")
    for fault in faults:
        code = mutated(code, *fault)
    return ("rules.inc", rules), ("generated.inc", code)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_cinema", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    faults, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_cinema", generated(faults)), case)
    assert status == CHECK_FAILED, \
        f"royale_cinema with a fault ({control}) passed '{case}': the test cannot see it ({output})"
    assert message in output, \
        f"royale_cinema with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
