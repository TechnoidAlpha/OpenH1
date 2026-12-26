"""The real fire on Glassed's own AI (glassed_ai.c's glassed_ai_fire, royale_beam.c's royale_beam_burn_unit and the hit
it shares with the players' fire): the Covenant, the Marines and the Hunters behind the front die in the time a player
does and those ahead of it are not touched; each is hit once a second on a tick of its own, so a front that takes them
all ends three in a tick at most; never a unit a player has, never on a client, and only while the fire burns players
(PLAY and ENDGAME)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["burns", "once-a-second", "spread", "players-safe", "host-only", "flag"]

# the code taken apart, and the case that must catch each fault
NEGATIVE_CONTROLS = {
    # every unit burnt on one tick: a surge over them all ends them all at once
    "all-at-once": (("(time + tracked) % TICKS_PER_SECOND", "time % TICKS_PER_SECOND"), "spread"),
    # a second's share each tick
    "each-tick": (("(time + tracked) % TICKS_PER_SECOND != 0 || ", ""), "once-a-second"),
    # the fire everywhere
    "ahead-of-the-fire": (("\tif (royale_beam_depth(&position) <= 0.0f)\n\t\treturn FALSE;\n", ""), "burns"),
    # a tick's share of the fire a second
    "a-tick-share": (("royale_beam.status.damage_per_second * seconds", "royale_beam.status.damage_per_second / 30.0f"),
                     "burns"),
    # a unit a player has burnt twice over, or one in the gulag under the burning land
    "player-burnt": ((" || unit->unit.player_index != NONE", ""), "players-safe"),
    # a client dealing its host's damage again
    "client-burns": (("network_game_distributed_client() || ", ""), "host-only"),
    # the fire still burning once the match is over
    "at-results": (("(phase != ROYALE_PHASE_PLAY && phase != ROYALE_PHASE_ENDGAME)", "FALSE"), "host-only"),
    # any unit hit by the fire taken for one it ended
    "hit-is-death": (("return !unit || TEST_FLAG(unit->object.damage_flags, _object_dead_bit);", "return TRUE;"), "flag"),
}


def define(source, name):
    return re.search(r"^#define " + name + r"\b.*$", source, re.M).group(0)


def generated(fault=None):
    ai = read("port/linux/game/glassed_ai.c")
    beam = read("port/linux/game/royale_beam.c")
    royale = read("port/linux/game/royale.h")
    rules = read("port/linux/game/glassed_ai_rules.c")
    header = "\n".join([
        read("port/linux/game/glassed_ai_rules.h"),
        define(read("port/linux/include/halo_port_limits.h"), "HALO_PORT_MAXIMUM_NETWORK_PLAYERS"),
        define(royale, "ROYALE_MAXIMUM_PLAYERS"),
        define(royale, "ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH"),
        enum_with(royale, "ROYALE_PHASE_LOBBY"),
        structure(royale, "royale_glassed_boss"),
        define(beam, "ROYALE_BEAM_DAMAGE_SCALE"),
        # (the lane's own state, whole)
        define(ai, "GLASSED_AI_MAXIMUM_TRACKED"),
        define(ai, "GLASSED_AI_BOSS_UNITS"),
        define(ai, "GLASSED_AI_BOSS_STATE_BYTES"),
        define(ai, "GLASSED_AI_BOSS_PRIZE_SEED"),
        enum_with(ai, "_glassed_ai_group_squad"),
        re.search(r"^static struct\n\{\n.*?\n\} glassed_ai;\n", ai, re.M | re.S).group(0),
    ]) + "\n"
    code = "\n".join([function(beam, name) for name in ["royale_beam_hit", "royale_beam_burn_unit"]] +
                     [function(ai, name) for name in ["glassed_ai_absolute", "glassed_ai_fire"]])
    if fault:
        code = mutated(code, *fault)
    return (("under_test_header.inc", header), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_ai_fire", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_ai_fire", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"glassed_ai_fire with a fault ({control}) passed '{case}': the test cannot see it"


# the fire goes over the units before their deaths are read, on the host, in the Covenant's own tick
def test_the_covenant_tick_asks_the_fire():
    text = function(read("port/linux/game/glassed_ai.c"), "glassed_ai_covenant_tick")
    call = "\t\tif (glassed_ai.placed)\n\t\t{\n\t\t\tglassed_ai_fire();\n\t\t\tglassed_ai_deaths();\n"
    assert text.count(call) == 1 and text.index("if (!network_game_distributed_client())") < text.index(call)


# the players' fire deals its tick's share through the same hit
def test_the_players_fire_shares_the_hit():
    text = function(read("port/linux/game/royale_beam.c"), "royale_beam_damage_tick")
    assert text.count("royale_beam_hit(unit_index, &position, per_tick);") == 1
