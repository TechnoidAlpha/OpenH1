"""The real fire on the players of a Glassed game (port/linux/game/royale_beam.c): it takes more the longer a player
stays in it, by the shipped island file's [fire] table, holds for a while outside and then cools, is cleared by a
death, a leave or a new player in the slot, is lighter for a player just back from the GULAG or by a beacon until
they hurt a player of another squad, is the stage's alone from the last surge on, and shows as a red that grows with
the time in it; each player's own, on the
host alone, never in the stage's numbers the rest reads, and with no table the same sums as before."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["record-at-death", "slot-swapped", "build-up", "build-no-surges", "build-in-and-out", "build-just-back", "build-back-hurt", "build-last-surge", "build-cleared", "build-wash", "each-their-own", "who-burns",
         "host-only", "plain-status", "royale-as-before"]

# the code taken apart, and the case that must catch each fault
NEGATIVE_CONTROLS = {
    # no last surge read as one already started
    "no-surges-flat": (("last_surge != NONE && tick >= last_surge", "tick >= last_surge"), "build-no-surges"),
    # the same all the way, as before
    "build-flat": (("if (ticks < fire->full_ticks)", "return 1.0f;\n\tif (ticks < fire->full_ticks)"), "build-up"),
    # never more than the whole of the stage's damage
    "build-no-rise": (("if (ticks < fire->top_ticks)\n\t{", "return 1.0f;\n\tif (ticks < fire->top_ticks)\n\t{"),
                      "build-up"),
    # rising for ever
    "build-no-top": (("if (ticks < fire->top_ticks)\n\t{", "if (TRUE)\n\t{"), "build-up"),
    # the count never stops, so it takes for ever to cool
    "count-uncapped": (("if (burn->inside < fire->top_ticks)", "if (TRUE)"), "build-up"),
    # cleared on leaving the fire
    "out-resets": (("\telse if (++burn->outside > fire->cool_ticks && burn->inside > 0)",
                    "\telse if ((burn->inside = 0), FALSE)"), "build-in-and-out"),
    # cools at once
    "cool-no-hold": (("++burn->outside > fire->cool_ticks", "++burn->outside > 0"), "build-in-and-out"),
    "never-cools": (("++burn->outside > fire->cool_ticks && burn->inside > 0", "FALSE"), "build-in-and-out"),
    # the hold counted once, not again after a touch
    "hold-not-restarted": (("\t\tburn->outside = 0;\n\t\tif (burn->inside < fire->top_ticks)",
                            "\t\tif (burn->inside < fire->top_ticks)"), "build-in-and-out"),
    "back-never": (("burn->back = fire->back_ticks;", "burn->back = 0;"), "build-just-back"),
    # its time run while still aboard or falling
    "back-from-the-call": (("if (burn->back > 0 && (state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED))",
                            "if (burn->back > 0)"), "build-just-back"),
    "back-for-ever": (("\t\tburn->back--;\n", ""), "build-just-back"),
    "back-on-first-drop": (("burn->state == ROYALE_PLAYER_SPECTATING) &&",
                            "burn->state == ROYALE_PLAYER_SPECTATING || burn->state == ROYALE_PLAYER_NONE) &&"),
                           "build-just-back"),
    "back-gulag-only": ((" || burn->state == ROYALE_PLAYER_SPECTATING) &&", ") &&"), "build-just-back"),
    "back-hurt-ignored": (("royale_beam_burns[slot].back = 0;", ""), "build-back-hurt"),
    "back-mate-ends-it": ((" || royale_glassed_mates(attacker, victim))", ")"), "build-back-hurt"),
    "back-self-ends-it": ((" || attacker == victim", ""), "build-back-hurt"),
    # armed again by the step from the Pelican to the fall
    "back-armed-again-in-the-air": (("burn->state == ROYALE_PLAYER_SPECTATING) &&",
                                     "burn->state == ROYALE_PLAYER_SPECTATING || "
                                     "burn->state == ROYALE_PLAYER_IN_PELICAN) &&"), "build-back-hurt"),
    # a returner still lighter in the last surge
    "last-surge-halves-back": (("\tif (flat)\n\t\tburn->back = 0;\n", ""), "build-last-surge"),
    # still building in the last surge
    "last-surge-builds": (("flat ? 1.0f : royale_beam_build_share(", "royale_beam_build_share("), "build-last-surge"),
    # the check over once the sweep is done
    "last-surge-lets-off": (("tick >= last_surge;", "tick >= last_surge && tick < 13500;"), "build-last-surge"),
    "wash-flat": (("0.6f + 0.4f * build;", "1.0f + 0.0f * build;"), "build-wash"),
    "wash-last-surge-fades": (("return flat && wash < 1.0f ? 1.0f : wash;", "return flat && FALSE ? 1.0f : wash;"),
                              "build-wash"),
    "death-keeps-heat": (("\t\tburn->inside = 0;\n\t\tburn->outside = 0;\n", ""), "build-cleared"),
    # a new player takes the count of the one who left
    "slot-keeps-heat": (("if (burn->holder != holder)", "if (!burn->holder)"), "build-cleared"),
    "swapped-slot-keeps-heat": (("if (burn->holder != holder)", "if (!burn->holder)"), "slot-swapped"),
    # the count cleared before the hit that kills, so the death says 0
    "heat-cleared-before-the-hit": (("royale_beam_hit(unit_index, &position, per_tick);",
                                     "royale_beam_burns[slot].heat = 0;\n\t\troyale_beam_hit(unit_index, &position, per_tick);"),
                                    "record-at-death"),
    # every player burnt by the first slot's time in it
    "share-of-first-slot": (("per_tick *= royale_beam_burns[slot].share;", "per_tick *= royale_beam_burns[0].share;"),
                            "each-their-own"),
    "gulag-burns-here": (("return state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED;",
                          "return state == ROYALE_PLAYER_ALIVE || state == ROYALE_PLAYER_DOWNED || "
                          "state == ROYALE_PLAYER_GULAG;"), "who-burns"),
    "client-deals": (("if (network_game_distributed_client() || royale_beam.damage == NONE ||",
                      "if (royale_beam.damage == NONE ||"), "host-only"),
    # the share written into the stage's own damage, which the AI's fire and the HUD read
    "share-into-status": (("per_tick *= royale_beam_burns[slot].share;",
                           "per_tick *= royale_beam_burns[slot].share, "
                           "royale_beam.status.damage_per_second *= royale_beam_burns[slot].share;"), "plain-status"),
    # Royale's players built up too, with no table
    "royale-builds": (("if (royale_beam_fire.on && VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))",
                       "if (VALID_INDEX(slot, ROYALE_MAXIMUM_PLAYERS))"), "royale-as-before"),
}

FUNCTIONS = ["royale_beam_fire_set", "royale_beam_state_burns", "royale_beam_build_share", "royale_beam_burn_flat",
             "royale_beam_wash", "royale_beam_burn_step", "royale_beam_back_over", "royale_beam_burn_tick", "royale_beam_hit",
             "royale_beam_damage_tick", "royale_beam_burn_record",
             "royale_beam_player_hurt"]


def shipped_fire():
    """The shipped island file's [fire] table, as struct royale_glassed_fire's values."""
    table = read("port/assets/glassed/b30.toml").split("\n[fire]\n", 1)[1].split("\n[", 1)[0]
    values = dict(re.findall(r"^(\w+)\s*=\s*([\d.]+)", table, re.M))
    names = re.findall(r"^\treal (\w+);", structure(read("port/linux/game/royale.h"), "royale_glassed_fire"), re.M)
    return "{ " + ", ".join(f"{float(values[name])}f" for name in names) + " }"


def generated(fault=None):
    header = read("port/linux/game/royale.h")
    beam = read("port/linux/game/royale_beam.c")
    top = "\n".join([
        re.search(r"^#define HALO_PORT_MAXIMUM_NETWORK_PLAYERS\b.*$",
                  read("port/linux/include/halo_port_limits.h"), re.M).group(0),
        re.search(r"^#define ROYALE_MAXIMUM_PLAYERS\b.*$", header, re.M).group(0),
        re.search(r"^#define ROYALE_BEAM_DAMAGE_SCALE\b.*$", beam, re.M).group(0),
        enum_with(header, "ROYALE_PLAYER_NONE = -1"),
        structure(header, "royale_glassed_fire"),
        structure(beam, "royale_beam_fire"),
        structure(beam, "royale_beam_burn"),
        f"#define SHIPPED_FIRE {shipped_fire()}",
    ]) + "\n"
    code = "\n".join(function(beam, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("under_test_header.inc", top), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_beam_burn", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_beam_burn", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_beam_burn with a fault ({control}) passed '{case}': the test cannot see it"


def wiring(beam):
    """Where the beam starts and ticks the players' fire: [] if all is there."""
    found = []
    start = function(beam, "royale_beam_start")
    if "csmemset(royale_beam_burns, 0, sizeof(royale_beam_burns));" not in start:
        found.append("a match starts with the last one's time in the fire")
    if "if (glassed && glassed->fire_count > 0)\n\t\troyale_beam_fire_set(&royale_beam_fire, &glassed->fire," \
            not in start:
        found.append("the island file's table is not taken")
    tick = function(beam, "royale_beam_tick")
    if "\troyale_beam_burn_tick();\n\troyale_beam_damage_tick();\n" not in tick:
        found.append("the count is not moved before the damage is dealt")
    return found


def hits_told(royale):
    """Royale's hook for a player's hit on a player: [] if the engine has it and it tells both."""
    found = []
    if "royale.engine.player_damaged_player = royale_player_damaged_player;" not in \
            function(royale, "royale_engine_get"):
        found.append("the engine is not given the hook")
    hook = function(royale, "royale_player_damaged_player")
    if "royale.slayer.player_damaged_player(damaging_player_index, dead_player_index, damage_type);" not in hook:
        found.append("Slayer's own is not called")
    if "royale_beam_player_hurt(damaging_player_index, dead_player_index);" not in hook:
        found.append("the fire is not told")
    return found


def test_the_fire_is_told_of_hits():
    assert hits_told(read("port/linux/game/royale.c")) == []


HOOK_CONTROLS = {
    "hook-not-set": ("\troyale.engine.player_damaged_player = royale_player_damaged_player;\n", ""),
    "hook-skips-slayer": ("royale.slayer.player_damaged_player(damaging_player_index", "(void)(damaging_player_index"),
    "hook-not-told": ("\troyale_beam_player_hurt(damaging_player_index, dead_player_index);\n", ""),
    "hook-told-backwards": ("\troyale_beam_player_hurt(damaging_player_index, dead_player_index);",
                            "\troyale_beam_player_hurt(dead_player_index, damaging_player_index);"),
}


@pytest.mark.parametrize("control", HOOK_CONTROLS)
def test_hook_control(control):
    royale = read("port/linux/game/royale.c")
    assert hits_told(mutated(royale, *HOOK_CONTROLS[control])), f"a fault ({control}) went unseen"


def red(beam):
    """The screen's red by the time in the fire: [] if both the wash and the burning edges take it."""
    draw = function(beam, "royale_beam_draw")
    found = []
    if "royale_beam_wash(royale_beam_build_share(&royale_beam_fire, royale_beam_burns[slot].inside)," not in draw:
        found.append("the red is not worked out from the time in the fire")
    if "if (depth > 0.0f && royale_beam_fire.on)" not in draw:
        found.append("the red changes outside the fire or with no table")
    for alpha in ("wash * (0.11f + 0.05f * pulse)", "wash * alpha * 0.55f"):
        if alpha not in draw:
            found.append(f"{alpha} is not drawn")
    return found


def test_the_red_follows_the_fire():
    assert red(read("port/linux/game/royale_beam.c")) == []


RED_CONTROLS = {
    "wash-not-worked-out": ("wash = royale_beam_wash(", "wash = 1.0f * ("),
    "wash-outside-too": ("if (depth > 0.0f && royale_beam_fire.on)", "if (royale_beam_fire.on)"),
    "haze-unchanged": ("wash * (0.11f + 0.05f * pulse)", "0.11f + 0.05f * pulse"),
    "edges-unchanged": ("wash * alpha * 0.55f", "alpha * 0.55f"),
}


@pytest.mark.parametrize("control", RED_CONTROLS)
def test_red_control(control):
    beam = read("port/linux/game/royale_beam.c")
    assert red(mutated(beam, *RED_CONTROLS[control])), f"a fault ({control}) went unseen"


def test_the_beam_counts_the_fire():
    assert wiring(read("port/linux/game/royale_beam.c")) == []


WIRING_CONTROLS = {
    "start-keeps-heat": ("sizeof(royale_beam_burns));\n\troyale_beam.play_start = NONE;\n\troyale_beam.hum",
                         "sizeof(royale_beam_burns[0]));\n\troyale_beam.play_start = NONE;\n\troyale_beam.hum"),
    "fire-not-set": ("if (glassed && glassed->fire_count > 0)", "if (FALSE)"),
    "burn-after-damage": ("\troyale_beam_burn_tick();\n\troyale_beam_damage_tick();\n",
                          "\troyale_beam_damage_tick();\n\troyale_beam_burn_tick();\n"),
}


@pytest.mark.parametrize("control", WIRING_CONTROLS)
def test_wiring_control(control):
    beam = read("port/linux/game/royale_beam.c")
    assert wiring(mutated(beam, *WIRING_CONTROLS[control])), f"a fault ({control}) went unseen"
