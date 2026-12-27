"""Glassed's island file's vehicles' spots (port/linux/game/royale_config.c's [[vehicle]] table): up to sixteen, each of
exactly three keys, each once (the kinds it may hold, "warthog", "ghost" or a list of them each once; a place inside
the play bounds and outside the gulag's and every blocked box; a yaw in radians from -pi to pi), or the whole file is
refused; Royale's reader skips them; the hash takes them only when a file has some, beacons or not, so Glassed's b30
before its spots and a file of beacons alone hash as before. The shipped spots stand clear of the loot, the pods and
each other. The draw (port/linux/game/royale_vehicles.c's royale_vehicles_draw): three Warthogs and three Ghosts on
spots that may hold them, none twice, every spot in its turn, the same for a seed, from a seed of its own and never
the game's shared one, fewer when the spots run out. The test's switch (royale_vehicles_switch_parse) is read
strictly: "off", "make" or "make:<second>:<slot>" in whole numbers in range, or nothing. The fire's count of a vehicle
(royale_vehicles_fire_step): taken only after a grace with no living rider behind the front, a taking not yet done
called off when a living rider is in it, and a vehicle that does not die tried again a few times, then left. What
every machine draws burnt (royale_vehicles_drawn_burnt): a Warthog of its list, by its whole handle, dead; and a
burnt Warthog's light (royale_vehicles_burnt_color): soot's share of it, a little warm."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import (CHECK_FAILED, build, constant, enum_with, function, mutated, read, run,  # noqa: E402
                     skip_without_32_bit_abi, structure)

CASES = ["vehicles-read", "royale-skips", "pinned-hashes", "hash-tiers", "refusals", "switch-parse", "fire-grace",
         "fire-call-off", "fire-retry", "burnt-which", "burnt-color", "spots-apart", "draw-shipped", "draw-same-seed",
         "draw-own-seed", "draw-short"]

# a check taken out, the case that must catch it, and the check's message it must fail at
NEGATIVE_CONTROLS = {
    # (the vehicles) never read
    "vehicles-skipped": (('if (array && glassed && !strcmp(name, "vehicle"))', "if (FALSE)"), "vehicles-read",
                         "two vehicles read as"),
    # a seventeenth spot taken: the count check kept, the table skipped as one not known (so nothing is written
    # past the sixteen, and the case fails at its count check, not by what lies past the array)
    "seventeenth-spot-read": (("if (glassed->vehicle_count >= ROYALE_GLASSED_MAXIMUM_VEHICLES)\n\t\t\t\t\tgoto fail;",
                               "if (glassed->vehicle_count >= ROYALE_GLASSED_MAXIMUM_VEHICLES)\n\t\t\t\t{\n"
                               "\t\t\t\t\tsection = _section_unknown;\n\t\t\t\t\tcontinue;\n\t\t\t\t}"),
                              "refusals", "a seventeenth spot read"),
    # a kind it does not know taken (as a flag past the known kinds)
    "unknown-kind-read": (("\t\tif (kind == (short)NUMBEROF(names))\n\t\t\treturn FALSE;\n", ""),
                          "refusals", "a kind of scorpion read"),
    # a kind given as a number taken as the kind's number
    "number-kind-read": (("\tif (!value->is_string)\n\t\treturn FALSE;\n",
                          "\tif (!value->is_string)\n\t{\n\t\t*kinds = (short)FLAG((short)value->numbers[0]);\n"
                          "\t\treturn TRUE;\n\t}\n"),
                         "refusals", "a kind given as a number read"),
    # a kind given twice taken as once
    "repeated-kind-read": (("\t\tif (TEST_FLAG(flags, kind))\n\t\t\treturn FALSE;\n", ""),
                           "refusals", "a kind given twice read"),
    # a list of kinds taken as its first
    "first-kind-only": (("\tfor (index = 0; index < value->count; index++)\n\t{\n\t\tshort kind;",
                         "\tfor (index = 0; index < 1; index++)\n\t{\n\t\tshort kind;"),
                        "vehicles-read", "the two kinds read as"),
    # a key missing let through: the kind, the place, the yaw
    "no-kind-read": (("\t\tif (!TEST_FLAG(vehicle_keys[index], _vehicle_key_kind))\n\t\t\treturn FALSE;\n", ""),
                     "refusals", "a vehicle with no kind read"),
    "no-position-read": (("\t\tif (!TEST_FLAG(vehicle_keys[index], _vehicle_key_position))\n\t\t\treturn FALSE;\n", ""),
                         "refusals", "a vehicle with no position read"),
    "no-yaw-read": (("\t\tif (!TEST_FLAG(vehicle_keys[index], _vehicle_key_yaw))\n\t\t\treturn FALSE;\n", ""),
                    "refusals", "a vehicle with no yaw read"),
    # a key given twice let through (the second taken)
    "repeated-key-read": (("\t\t\t\tif (TEST_FLAG(vehicle_keys[vehicle], bit))\n\t\t\t\t\tgoto fail;\n", ""),
                          "refusals", "a repeated key read"),
    # an unknown key skipped, as the beacons skip one
    "unknown-key-read": (("if (bit == NONE)\n\t\t\t\t\tgoto fail;", "if (bit == NONE)\n\t\t\t\t\tcontinue;"),
                         "refusals", "an unknown key read"),
    # a yaw of any size taken (one written in degrees)
    "yaw-unbounded": ((" && vehicle->yaw >= -ROYALE_CONFIG_VEHICLE_YAW_LIMIT &&\n\t\t\tvehicle->yaw <= "
                       "ROYALE_CONFIG_VEHICLE_YAW_LIMIT;", ";"), "refusals", "a yaw of 3.5 read"),
    # a vehicle outside the play bounds let through: on x, on y, on z, each alone
    "outside-x-read": (("\t\tif (vehicle->position.x < config->bounds.minimum.x || vehicle->position.x > "
                        "config->bounds.maximum.x)\n\t\t\treturn FALSE;\n", ""),
                       "refusals", "a vehicle past the bounds on x read"),
    "outside-y-read": (("\t\tif (vehicle->position.y < config->bounds.minimum.y || vehicle->position.y > "
                        "config->bounds.maximum.y)\n\t\t\treturn FALSE;\n", ""),
                       "refusals", "a vehicle past the bounds on y read"),
    "outside-z-read": (("\t\tif (vehicle->position.z < config->bounds.minimum.z || vehicle->position.z > "
                        "config->bounds.maximum.z)\n\t\t\treturn FALSE;\n", ""),
                       "refusals", "a vehicle past the bounds on z read"),
    # a vehicle inside a blocked box, or the gulag's, let through
    "blocked-read": (("if (royale_config_point_inside(&config->blocked_entrances[box].bounds, &vehicle->position))",
                      "if (FALSE)"), "refusals", "a vehicle inside a blocked box read"),
    "gulag-read": (("if (royale_config_point_inside(&config->gulag.bounds, &vehicle->position))", "if (FALSE)"),
                   "refusals", "a vehicle inside the gulag's box read"),
    # the vehicles hashed when there are none: every Glassed hash moves
    "vehicles-hashed-always": (("unsigned long vehicle_size = glassed->vehicle_count > 0 ?",
                                "unsigned long vehicle_size = TRUE ?"), "pinned-hashes",
                               "Glassed's b30 before its spots hashes to"),
    # the vehicles never hashed
    "vehicles-unhashed": (("unsigned long vehicle_size = glassed->vehicle_count > 0 ?",
                           "unsigned long vehicle_size = FALSE ?"), "hash-tiers",
                          "vehicles with no beacons left out of the hash"),
    # the vehicles hashed only when the file has beacons
    "vehicles-hashed-with-beacons": (("unsigned long vehicle_size = glassed->vehicle_count > 0 ?",
                                      "unsigned long vehicle_size = glassed->beacon_count > 0 ?"), "hash-tiers",
                                     "vehicles with no beacons left out of the hash"),
    # with beacons, the first part cut at the struct's end (the vehicles' bytes in it): a file of beacons alone moves
    "beacons-cut-at-end": (("? (unsigned long)offsetof(struct royale_glassed_config, vehicle_count) :",
                            "? (unsigned long)sizeof(*glassed) :"), "pinned-hashes",
                           "a file of one beacon hashes to"),
}

# (the switch) a fault in its reading, the case that must catch it, and the check's message it must fail at
SWITCH_CONTROLS = {
    # a slot past the players' taken
    "slot-unbounded": (("ROYALE_MAXIMUM_PLAYERS - 1 };", "999999999 };"), "switch-parse", '"make:40:128" read'),
    # a missing slot read as slot 0 (as atol read one)
    "missing-slot-read": (("\t\tif (*cursor != ':')\n\t\t\treturn _vehicles_switch_refused;\n\t\tcursor++;",
                           "\t\tif (*cursor == 0)\n\t\t\tbreak;\n\t\tif (*cursor != ':')\n\t\t\treturn _vehicles_switch_refused;\n"
                           "\t\tcursor++;"), "switch-parse", '"make:40" read'),
    # anything after the slot taken as the end
    "trailing-text-read": (("\tif (*cursor != 0)\n\t\treturn _vehicles_switch_refused;\n\tif (numbers[0] < 1)", "\tif (numbers[0] < 1)"),
                           "switch-parse", '"make:40:1x" read'),
    # match second 0 taken
    "second-zero-read": (("\tif (numbers[0] < 1)\n\t\treturn _vehicles_switch_refused;\n", ""), "switch-parse",
                         '"make:0:0" read'),
    # "off" not known: refused, the gametype deciding
    "off-unread": (('if (!strcmp(value, "off"))', "if (FALSE)"), "switch-parse", '"off" read as'),
    # anything starting "off" taken as it
    "off-prefix-read": (('if (!strcmp(value, "off"))', 'if (!strncmp(value, "off", 3))'), "switch-parse",
                        '"off:1" read'),
}

# (the draw) a fault in it, the case that must catch it, and the check's message it must fail at
DRAW_CONTROLS = {
    # a spot's kinds not looked at: a Ghost on a Warthog's spot
    "draw-kinds-ignored": (("if (!drawn[index] && TEST_FLAG(spots[index].kinds, kind))", "if (!drawn[index])"),
                           "draw-shipped", "which may not hold it"),
    # a spot drawn not taken out: drawn twice
    "draw-spot-twice": (("\t\t\tdrawn[index] = TRUE;\n", ""), "draw-shipped", "drawn twice"),
    # the last open spot never drawn (a range one short)
    "draw-last-never": (("seed_random_range(&vehicles_seed, 0, open_count)",
                         "seed_random_range(&vehicles_seed, 0, open_count - 1)"), "draw-shipped", "never drawn as"),
    # one vehicle too many of each kind
    "draw-too-many": (("made < wanted[kind] &&", "made <= wanted[kind] &&"), "draw-shipped", "drew 8"),
    # the match's seed not taken: every match draws the same spots
    "draw-unseeded": (("unsigned long vehicles_seed = seed ^ 0x76656869UL;",
                       "unsigned long vehicles_seed = 0x76656869UL;"), "draw-same-seed", "every seed draws alike"),
    # drawn from the game's shared random numbers: every later draw of the game's moves
    "draw-shared-random": (("seed_random_range(&vehicles_seed,", "seed_random_range(get_global_random_seed_address(),"),
                           "draw-own-seed", "the game's shared random moved"),
    # a kind with no spot left ends the draw: no Ghosts when no Warthog spot is left
    "draw-stops-all": (("if (open_count == 0)\n\t\t\t\tbreak;", "if (open_count == 0)\n\t\t\t\treturn count;"),
                       "draw-short", "the two spots drew"),
}

# (the fire) a fault in its count, the case that must catch it, and the check's message it must fail at
FIRE_CONTROLS = {
    # no grace: taken on the first tick with no living rider
    "no-grace": (("if (++clock->riderless_ticks <= grace_ticks)", "if (++clock->riderless_ticks <= 0)"), "fire-grace",
                 "taken within the grace"),
    # a living rider not seen: the count goes on with one in it
    "rider-unseen": (("if (!behind || living_rider)\n", "if (!behind)\n"), "fire-grace", "taken with a living rider"),
    # the count kept across a tick with a living rider (the rider seen, the count not started again)
    "rider-keeps-count": (("{\n\t\tclock->riderless_ticks = 0;\n\t\treturn _vehicles_fire_wait;",
                           "{\n\t\tclock->riderless_ticks *= behind;\n\t\treturn _vehicles_fire_wait;"),
                          "fire-grace", "the count kept across a tick with a living rider"),
    # the count kept across a tick ahead of the front
    "ahead-keeps-count": (("{\n\t\tclock->riderless_ticks = 0;\n\t\treturn _vehicles_fire_wait;",
                           "{\n\t\tclock->riderless_ticks *= !living_rider;\n\t\treturn _vehicles_fire_wait;"),
                          "fire-grace", "the count kept across a tick ahead of the front"),
    # a taking never called off
    "no-call-off": (("\t\tif (living_rider)\n", "\t\tif (FALSE)\n"),
                    "fire-call-off", "a rider's getting in not called off"),
    # a taking called off but the count kept: taken again at once when the rider goes
    "call-off-keeps-count": (("\t\t\tclock->riderless_ticks = 0;\n\t\t\treturn _vehicles_fire_call_off;",
                              "\t\t\tclock->riderless_ticks = grace_ticks;\n\t\t\treturn _vehicles_fire_call_off;"),
                             "fire-call-off", "taken again within a grace of the rider's going"),
    # never tried again
    "no-retry": (("return clock->tries > ROYALE_VEHICLES_FIRE_TRIES ? _vehicles_fire_left : _vehicles_fire_again;",
                  "return clock->tries > ROYALE_VEHICLES_FIRE_TRIES ? _vehicles_fire_left : _vehicles_fire_wait;"),
                 "fire-retry", "tried again 0 times"),
    # tried without end: past the last try, left again and again
    "retry-unbounded": (("if (clock->tries > ROYALE_VEHICLES_FIRE_TRIES || ++clock->since_try < retry_ticks)",
                         "if (++clock->since_try < retry_ticks)"), "fire-retry", "left 26 times"),
    # tried again each tick
    "retry-each-tick": (("++clock->since_try < retry_ticks", "++clock->since_try < 1"), "fire-retry",
                        "try 2 again at tick 1"),
    # the take not counted as a try: one try too many
    "take-not-counted": (("\tclock->taken = TRUE;\n\tclock->tries = 1;", "\tclock->taken = TRUE;\n\tclock->tries = 0;"),
                         "fire-retry", "tried again 5 times"),
    # a left vehicle never taken again: the take no longer starts the tries over
    "take-keeps-tries": (("\tclock->taken = TRUE;\n\tclock->tries = 1;", "\tclock->taken = TRUE;\n\tclock->tries += 1;"),
                         "fire-retry", "after the rider, tried again 0 times"),
}

# (drawn burnt) a fault in which object is drawn burnt or in its light, the case that must catch it, and the check's
# message it must fail at
BURNT_CONTROLS = {
    # a living Warthog of the list drawn burnt
    "burnt-alive": (("if (!dead || object_index == NONE)", "if (object_index == NONE)"), "burnt-which",
                    "a living Warthog drawn burnt"),
    # a dead Ghost of the list drawn burnt too
    "burnt-any-kind": (("return vehicles[index].kind == ROYALE_GLASSED_VEHICLE_WARTHOG;", "return TRUE;"),
                       "burnt-which", "a dead Ghost drawn burnt"),
    # matched by the slot alone: another object in a listed Warthog's slot (another salt) drawn burnt
    "burnt-by-slot": (("if (vehicles[index].object_index == object_index)",
                       "if (DATUM_INDEX_TO_ABSOLUTE_INDEX(vehicles[index].object_index) == "
                       "DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index))"),
                      "burnt-which", "another object in a listed Warthog's slot drawn burnt"),
    # any dead object drawn burnt, the list's or not
    "burnt-unlisted": (("\t}\n\treturn FALSE;\n}", "\t}\n\treturn TRUE;\n}"), "burnt-which",
                       "a dead object not of the list drawn burnt"),
    # the list read past its count (a slot left from before)
    "burnt-past-count": (("index < count;", "index < ROYALE_GLASSED_MAXIMUM_VEHICLES;"), "burnt-which",
                         "a dead Warthog past the list's count drawn burnt"),
    # a channel of the light left as it was
    "burnt-green-kept": (("\tcolor->green *= ROYALE_VEHICLES_BURNT_GREEN;\n", ""), "burnt-color",
                         "green kept at"),
    # the light brightened, not darkened
    "burnt-brighter": (("color->red *= ROYALE_VEHICLES_BURNT_RED;", "color->red /= ROYALE_VEHICLES_BURNT_RED;"),
                       "burnt-color", "red kept at"),
}

# the cases (and so their controls) whose results are bytes of the game's 32-bit ABI
ABI_DEPENDENT = {
    "pinned-hashes": "the hashes are of the structs' bytes as the game's 32-bit ABI lays them out",
    "royale-skips": "Royale's b30 hash is of its struct's bytes as the game's 32-bit ABI lays them out",
}

LIMITS = ["ROYALE_MAXIMUM_FLIGHT_PATHS", "ROYALE_MAXIMUM_BEAM_STAGES", "ROYALE_MAXIMUM_LOOT_SPOTS",
          "ROYALE_MAXIMUM_POD_SPOTS", "ROYALE_MAXIMUM_BLOCKED_ENTRANCES", "ROYALE_GLASSED_MAXIMUM_BEACONS",
          "ROYALE_GLASSED_MAXIMUM_VEHICLES", "ROYALE_GLASSED_MAXIMUM_COVENANT", "ROYALE_GLASSED_ENCOUNTER_NAME_LENGTH",
          "ROYALE_GLASSED_MAXIMUM_MARINES", "ROYALE_GLASSED_MAXIMUM_BOSSES", "ROYALE_GLASSED_MAXIMUM_DOORS",
          "ROYALE_GLASSED_DOOR_LINE_LENGTH", "ROYALE_GLASSED_MAXIMUM_GULAG_WAITS"]
STRUCTURES = ["royale_bounds", "royale_flight_path", "royale_beam_stage", "royale_loot_spot", "royale_glassed_vehicle",
              "royale_glassed_covenant", "royale_glassed_marines", "royale_glassed_boss", "royale_glassed_fire",
              "royale_glassed_door",
              "royale_glassed_config", "royale_blocked_entrance", "royale_gulag_arena", "royale_map_config"]


def generated(fault=None, switch_fault=None, fire_fault=None, burnt_fault=None, draw_fault=None):
    royale = read("port/linux/game/royale.h")
    body = read("port/linux/game/royale_config.c")
    body = re.sub(r'^#include [<"].*[>"]$', "", body, flags=re.M)
    body = body.replace('#include "royale_maps.inc"', "")
    if fault:
        body = mutated(body, *fault)
    head = "".join(re.search(r"^#define " + name + r" .*$", royale, re.M).group(0) + "\n" for name in LIMITS)
    head += enum_with(royale, "ROYALE_SIDE_NORTH = 0") + "\n" + enum_with(royale, "ROYALE_LOOT_COMMON = 0") + "\n"
    head += enum_with(royale, "ROYALE_BEAM_LINE = 0") + "\n" + enum_with(royale, "ROYALE_GLASSED_VEHICLE_WARTHOG = 0")
    head += "\n" + "\n".join(structure(royale, name) for name in STRUCTURES) + "\n"
    # (the built-in configs as the game has them: Royale's and Glassed's, tools/royale_maps.py's)
    head += "#include <math.h>\n#include <stddef.h>\n" + read("port/linux/game/royale_maps.inc") + "\n"
    vehicles = read("port/linux/game/royale_vehicles.c")
    code = enum_with(vehicles, "_vehicles_switch_refused = 0") + "\n" + function(vehicles, "royale_vehicles_switch_parse")
    if switch_fault:
        code = mutated(code, *switch_fault)
    limits = "".join(f"#define {name} {constant(source, name)}\n" for name, source in (
        ("ROYALE_VEHICLES_MAXIMUM_SECOND", vehicles),
        ("ROYALE_MAXIMUM_PLAYERS", royale + read("port/linux/include/halo_port_limits.h"))))
    fire = function(vehicles, "royale_vehicles_fire_step")
    if fire_fault:
        fire = mutated(fire, *fire_fault)
    tries = f"#define ROYALE_VEHICLES_FIRE_TRIES {constant(vehicles, 'ROYALE_VEHICLES_FIRE_TRIES')}"
    fire = "\n".join((tries, structure(vehicles, "royale_vehicles_fire_clock"),
                      enum_with(vehicles, "_vehicles_fire_wait"), fire))
    burnt = function(vehicles, "royale_vehicles_drawn_burnt") + "\n" + function(vehicles, "royale_vehicles_burnt_color")
    if burnt_fault:
        burnt = mutated(burnt, *burnt_fault)
    # (the shares of the light, fractions: constant() reads whole numbers alone)
    shares = "".join(re.search(r"^#define " + name + r" .*$", vehicles, re.M).group(0) + "\n" for name in
                     ("ROYALE_VEHICLES_BURNT_RED", "ROYALE_VEHICLES_BURNT_GREEN", "ROYALE_VEHICLES_BURNT_BLUE"))
    riders = f"#define ROYALE_VEHICLES_RIDERS_TEXT {constant(vehicles, 'ROYALE_VEHICLES_RIDERS_TEXT')}"
    burnt = "\n".join((shares + riders, structure(vehicles, "royale_vehicles_watched"), burnt))
    # (the draw: the game's seeded random, as the loot's plan takes it (test_royale_loot.py checks its constants), and
    # the lane's wanted counts)
    random = read("source/math/random_math.c")
    wanted = re.search(r"^static short const royale_vehicles_wanted\[.*$", vehicles, re.M).group(0)
    draw = function(vehicles, "royale_vehicles_draw")
    if draw_fault:
        draw = mutated(draw, *draw_fault)
    draw = "\n".join(("enum { RANDOM_A = 1664525L, RANDOM_C = 1013904223L };", function(random, "seed_random"),
                      function(random, "seed_random_range"), wanted, draw))
    return (("royale_config.inc", head + body), ("royale_vehicles_switch.inc", limits + code),
            ("royale_vehicles_fire.inc", fire), ("royale_vehicles_burnt.inc", burnt), ("royale_vehicles_draw.inc", draw))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    skip_without_32_bit_abi(ABI_DEPENDENT, case)
    status, output = run(build("royale_vehicles", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    """each fault fails its case at the check its control names, not at another the fault happens to break first"""
    fault, case, message = NEGATIVE_CONTROLS[control]
    skip_without_32_bit_abi(ABI_DEPENDENT, control, case)
    status, output = run(build("royale_vehicles", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_vehicles with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_vehicles with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"


@pytest.mark.parametrize("control", SWITCH_CONTROLS)
def test_switch_negative_control(control):
    """each fault in the switch's reading fails at the check its control names"""
    fault, case, message = SWITCH_CONTROLS[control]
    status, output = run(build("royale_vehicles", generated(switch_fault=fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_vehicles with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_vehicles with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"


@pytest.mark.parametrize("control", FIRE_CONTROLS)
def test_fire_negative_control(control):
    """each fault in the fire's count fails at the check its control names"""
    fault, case, message = FIRE_CONTROLS[control]
    status, output = run(build("royale_vehicles", generated(fire_fault=fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_vehicles with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_vehicles with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"


@pytest.mark.parametrize("control", BURNT_CONTROLS)
def test_burnt_negative_control(control):
    """each fault in what is drawn burnt, or in its light, fails at the check its control names"""
    fault, case, message = BURNT_CONTROLS[control]
    status, output = run(build("royale_vehicles", generated(burnt_fault=fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_vehicles with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_vehicles with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"


@pytest.mark.parametrize("control", DRAW_CONTROLS)
def test_draw_negative_control(control):
    """each fault in the draw fails at the check its control names"""
    fault, case, message = DRAW_CONTROLS[control]
    status, output = run(build("royale_vehicles", generated(draw_fault=fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_vehicles with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, \
        f"royale_vehicles with a fault ({control}) failed '{case}' at another check, not '{message}': {output}"
