"""The host's state of a Glassed game fits what is sent of a game type's state (port/linux/game/network_distributed.c's
MAXIMUM_GAME_STATE_SIZE) at its largest, summed from the real writers: a state that does not fit is not written, and the
clients get none."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import (CHECK_FAILED, build, constant, enum_with, function, mutated, read, run,  # noqa: E402
                     sanitizer_available, structure)

# (the 64-bit build, whose longs are the larger: the harness's sanitized builds are the machine's own)
SANITIZER = "undefined"

pytestmark = pytest.mark.skipif(not sanitizer_available(SANITIZER), reason="no 64-bit sanitized build here")


def without_includes(source):
    return re.sub(r"^#include .*$", "", source, flags=re.M)


def defines(source, *names):
    return [re.search(rf"^#define {name}\b.*$", source, re.M).group(0) for name in names]


def generated(fault=None):
    royale_h = read("port/linux/game/royale.h")
    royale = read("port/linux/game/royale.c")
    gulag_h = read("port/linux/game/royale_gulag.h")
    gulag = read("port/linux/game/royale_gulag.c")
    ai = read("port/linux/game/glassed_ai.c")
    rules_h = read("port/linux/game/glassed_ai_rules.h")
    slayer = read("source/game/game_engine_slayer.c")
    # (the word the game writes before the type's own, which the case adds)
    if "long postgame_state;" not in function(read("source/game/game_engine.c"), "game_engine_write_network_state"):
        raise LookupError("the game's word before the state is not the long the case adds")
    players = constant(royale_h + read("port/linux/include/halo_port_limits.h"), "ROYALE_MAXIMUM_PLAYERS")
    rules = "\n".join([
        f"#define ROYALE_MAXIMUM_PLAYERS {players}", f"#define HALO_PORT_MAXIMUM_NETWORK_PLAYERS {players}",
        read("port/linux/game/royale_rules.h") + without_includes(read("port/linux/game/royale_rules.c")),
        *re.findall(r"^#define ROYALE_GULAG_\w+.*$", gulag_h, re.M),
        *defines(royale_h, "ROYALE_GLASSED_MAXIMUM_BEACONS"), *defines(royale, "ROYALE_BEACON_MAXIMUM_CALLS"),
        f"#define MAXIMUM_GAME_STATE_SIZE "
        f"{constant(read('port/linux/game/network_distributed.c'), 'MAXIMUM_GAME_STATE_SIZE')}",
        structure(gulag_h, "royale_gulag_queue"), structure(gulag_h, "royale_gulag_waits"),
        structure(royale, "royale_beacon_call"),
        *defines(rules_h, "GLASSED_AI_TEAM_SLOTS", "GLASSED_AI_PROVOKED_BYTES"),
        *defines(ai, "GLASSED_AI_BOSS_UNITS", "GLASSED_AI_BOSS_STATE_BYTES", "GLASSED_AI_BOSS_STATE_FELL",
                 "GLASSED_AI_BOSS_STATE_TAKEN"),
        structure(slayer, "slayer_globals"), structure(slayer, "slayer_network_state"),
        *defines(slayer, "SLAYER_SPEED_UNITS"),
        "static struct slayer_globals slayer_globals;",
        "static struct { struct royale_rules rules; unsigned long config_hash; long clock_bytes;"
        " boolean beacon_spent[ROYALE_RULES_MAXIMUM_SQUADS];"
        " struct royale_beacon_call calls[ROYALE_BEACON_MAXIMUM_CALLS]; } royale;",
        "static struct { struct royale_gulag_queue queue; struct royale_gulag_waits waits; } royale_gulag;",
        "static struct { boolean fight, boss_down, prize_taken; unsigned char provoked[GLASSED_AI_PROVOKED_BYTES];"
        " long boss_killer, prize; short boss_count; long boss_unit[GLASSED_AI_BOSS_UNITS];"
        " long boss_death[GLASSED_AI_BOSS_UNITS]; } glassed_ai;",
    ]) + "\n"
    code = "\n".join([
        function(slayer, "game_engine_slayer_write_network_state"),
        *(function(gulag, name) for name in ("royale_gulag_queue_slot_byte", "royale_gulag_queue_write",
                                             "royale_gulag_waits_write", "royale_gulag_write_network_state",
                                             "royale_gulag_write_waits")),
        function(royale, "royale_beacon_write"), function(ai, "glassed_ai_write_four"),
        function(ai, "glassed_ai_write_network_state"), function(royale, "royale_write_network_state"),
    ])
    if fault:
        code = mutated(code, *fault)
    return ("rules.inc", rules), ("generated.inc", code)


def outcome(fault=None):
    return run(build("royale_state_room", generated(fault), sanitizer=SANITIZER), "worst")


def test_the_largest_state_fits():
    status, output = outcome()
    assert status == 0, output


CONTROLS = {
    # one waiter more than the two sent
    "a-third-waiter": ("return 1 + 5 * waits->count;", "return 1 + 5 * (waits->count + 1);"),
    # each slot of the rules' part eight bytes longer
    "a-larger-part": ("cursor += rules_size;", "cursor += rules_size + 8 * ROYALE_RULES_MAXIMUM_SLOTS;"),
}


@pytest.mark.parametrize("control", CONTROLS)
def test_negative_control(control):
    status, output = outcome(CONTROLS[control])
    assert status == CHECK_FAILED, f"the state with a fault ({control}) fitted: the test cannot see it ({output})"
