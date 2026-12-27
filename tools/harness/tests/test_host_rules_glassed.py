"""Host Controls' VEHICLES and the console's host_vehicles (port/linux/game/network_host_rules.c) in a Glassed game,
which makes its own vehicles: no row, no change by any way, in the lobby or in play, and the console says why; every
other gametype's change as it was, Royale's too."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run  # noqa: E402

RULES = "port/linux/game/network_host_rules.c"
CASES = ["glassed-rows", "glassed-step", "glassed-console", "others"]

GUARD = "\tif (host_rules_vehicles_glassed(rule, variant, options))\n\t\treturn FALSE;\n"

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # the row offered (upstream's rows)
    "row-shown": ((" ||\n\t\t\thost_rules_vehicles_glassed(rule, &variant, &options))", ")"), "glassed-rows"),
    # a change taken: every vehicle nobody rides deleted
    "step-taken": ((GUARD, ""), "glassed-step"),
    # ... in the lobby alone refused
    "refused-in-lobby-alone": ((GUARD, GUARD.replace("if (host", "if (host_rules_lobby() && host")), "glassed-step"),
    # the console's own words for a wrong set, not why
    "console-says-other": (("host_rules_vehicles_glassed(_host_rule_vehicles, &variant, &options))\n", "FALSE)\n"), "glassed-console"),
    # every gametype refused
    "refused-for-all": (("&& glassed_island_variant(variant, options);", ";"), "others"),
    # every rule refused in Glassed
    "every-rule-refused": (("return (rule == _host_rule_vehicles || rule == _host_rule_vehicles_blue) &&", "return"),
                           "glassed-step"),
}

FUNCTIONS = ("host_rules_flag", "network_host_rules_vehicle_step", "network_host_rules_set_vehicles",
             "network_host_rules_change", "network_host_rules_client_side", "network_host_rules_live_for",
             "network_host_rules_available", "host_rules_lobby", "host_rules_current", "host_rules_custom_vehicles",
             "host_rules_vehicles_glassed", "network_host_rules_waits", "network_host_rules_rows", "host_rules_set_game",
             "host_rules_apply", "network_host_rules_step", "host_rules_word", "host_rules_named",
             "network_host_rules_console")


def generated(fault=None):
    engine, code, header = (read(path).replace("\r\n", "\n") for path in (
        "source/game/game_engine.h", RULES, "port/linux/game/network_host_rules.h"))
    config = "\n".join([
        enum_with(engine, "game_engine_ctf"), enum_with(engine, "_game_mode_glassed"),
        enum_with(engine, "_game_variant_draw_object_in_motion_sensor_bit = 0,"),
        enum_with(engine, "_loadout_category = 0,"), enum_with(engine, "_loadout_weapon_none = 0,"),
        enum_with(engine, "_variant_vehicle_warthog = 0,"),
        enum_with(header, "_host_rule_vehicles,"),
        re.search(r"^#define HOST_RULES_CLIENT_FLAGS .*$", header, re.M).group(0),
        *(f"#define {name} {constant(code, name)}" for name in ("HOST_RULES_VEHICLE_SETS", "HOST_RULES_XBOX_VEHICLE_SETS")),
    ]) + "\n"
    code = "\n\n".join(function(code, name) for name in FUNCTIONS)
    if fault:
        code = mutated(code, *fault)
    return (("config.inc", config), ("under_test.inc", code + "\n"))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("host_rules_glassed", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case = NEGATIVE_CONTROLS[control]
    status, output = run(build("host_rules_glassed", generated(fault)), case)
    assert status == CHECK_FAILED, f"host_rules_glassed with a fault ({control}) passed '{case}': the test cannot see it"
