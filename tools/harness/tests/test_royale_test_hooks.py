"""Royale's test settings (port/linux/game/royale.c's royale_test_setting, network_test.c's network_test_hooks):
HALO_ROYALE_* work in a network test's run alone, never in a player's game, where one machine's would part its
simulation from the host's. HALO_ROYALE_BRING_BACK's value (royale_test_bring_back_parse) is read strictly: whole
numbers in range or nothing, never a slot 0 made of a mistyped value. HALO_ROYALE_GULAG_KILL's kills
(royale_gulag.c's royale_gulag_test_kills_read) are read the same way, in a network test's run alone."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, function, mutated, read, run, structure  # noqa: E402

CASES = ["test_run", "player_game", "bring_back_parse", "gulag_kill"]

# a fault in the gate or the reading, the case that must catch it, and the check's message it must fail at (None:
# any of the case's)
NEGATIVE_CONTROLS = {
    # the gate gone: the environment's settings taken in any game
    "no-gate": (("if (!network_test_hooks())", "if (FALSE)"), "player_game", None),
    # the test's run refused too
    "never": (("return config_string(\"debug.network_test\")[0] != 0;", "return FALSE;"), "test_run", None),
    # (HALO_ROYALE_BRING_BACK) a part with no digits taken as 0, as atol did: "70:" a slot 0
    "empty-part-read": (("if (digits == 0 || number > limits[count])", "if (number > limits[count])"),
                        "bring_back_parse", '"70:" read'),
    # anything after the digits taken as the end
    "trailing-junk-read": (("\t\telse\n\t\t\treturn FALSE;\n\t}", "\t\telse\n\t\t\tcursor = NULL;\n\t}"),
                           "bring_back_parse", '"70x" read'),
    # a slot past the players' taken
    "slot-unbounded": (("ROYALE_RULES_MAXIMUM_SLOTS - 1,", "999999999,"), "bring_back_parse", '"70:128" read'),
    # a beacon past any file's taken
    "beacon-unbounded": (("ROYALE_GLASSED_MAXIMUM_BEACONS - 1 };", "999999999 };"), "bring_back_parse",
                         '"70:5:8" read'),
    # a fourth part taken
    "fourth-part-read": (("\tif (cursor)\n\t\treturn FALSE;\n", ""), "bring_back_parse", '"70:5:2:1" read'),
    # (HALO_ROYALE_GULAG_KILL) read outside a network test's run
    "kill-hook-outside-a-test": (('royale_test_setting("HALO_ROYALE_GULAG_KILL")', 'getenv("HALO_ROYALE_GULAG_KILL")'),
                                 "gulag_kill", "a player's game took the kills"),
    # a bad value taken up to where it goes wrong
    "kill-hook-loose": (("if (*cursor++ != ',')\n\t\t\treturn 0;", "if (*cursor++ != ',')\n\t\t\treturn count;"),
                        "gulag_kill", '"70:5 " read'),
}


def generated(fault=None):
    royale = read("port/linux/game/royale.c")
    test = read("port/linux/game/network_test.c")
    gulag = read("port/linux/game/royale_gulag.c")
    players = constant(read("port/linux/game/royale.h") + read("port/linux/include/halo_port_limits.h"),
                       "ROYALE_MAXIMUM_PLAYERS")
    limits = "".join(f"#define {name} {constant(source, name)}\n" for name, source in (
        ("ROYALE_TEST_MAXIMUM_SECOND", royale), ("ROYALE_RULES_MAXIMUM_SLOTS", read("port/linux/game/royale_rules.h")),
        ("ROYALE_GLASSED_MAXIMUM_BEACONS", read("port/linux/game/royale.h"))))
    code = "\n\n".join([function(test, "network_test_hooks"), function(royale, "royale_test_setting"),
                        function(royale, "royale_debug_seconds"), function(royale, "royale_test_bring_back_parse")])
    limits += f"#define ROYALE_MAXIMUM_PLAYERS {players}\n" + "".join(
        f"#define {name} {constant(gulag, name)}\n"
        for name in ("ROYALE_GULAG_MAXIMUM_TEST_KILLS", "ROYALE_GULAG_TEST_MAXIMUM_SECOND"))
    code += "\n\n" + "\n".join([
        structure(gulag, "royale_gulag_test_kill"),
        "static struct { struct royale_gulag_test_kill debug_kills[ROYALE_GULAG_MAXIMUM_TEST_KILLS]; "
        "short debug_kill_count; } royale_gulag;",
        *(function(gulag, name) for name in ("royale_gulag_test_number", "royale_gulag_test_kills_parse",
                                             "royale_gulag_test_kills_read"))])
    if fault:
        code = mutated(code, *fault)
    return (("under_test.inc", limits + code),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_test_hooks", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_test_hooks", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_test_hooks with a fault ({control}) passed '{case}': the test cannot see it"
    assert message is None or message in output, \
        f"royale_test_hooks with a fault ({control}) failed '{case}' at another check than {message!r}:\n{output}"
