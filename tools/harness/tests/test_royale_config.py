"""The real Royale map config reader (port/linux/game/royale_config.c): a good file reads; a value out of range (an
infinity or a NaN, a box upside down, a structure BSP the scenario cannot have, a speed or a beam stage's duration of
nothing) refuses the whole file, so no machine plays a broken map; a Glassed game reads Glassed's own file, and its own
keys (a ring, its surges, the gulag's closing surge) beside a map config Royale's reader would make; Royale's b30 hashes
as master's; Glassed's beacons (up to eight, each placed inside the play bounds) read, Royale's reader skipping them,
and Glassed's shipped b30, which has none, hashes as before they were read (up to its vehicles' spots, which
test_royale_vehicles.py takes)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, mutated, read, run, structure  # noqa: E402

CASES = ["good", "not-finite", "bounds", "structure-bsp", "speed-duration", "glassed-file", "glassed-keys",
         "royale-hash", "beacons", "glassed-hash"]

# a check taken out, the case that must catch it, and (where given) the check's message it must fail at
NEGATIVE_CONTROLS = {
    "infinity-read": (("number - number != 0.0 || ", ""), "not-finite"),
    "upside-down-read": (("return bounds->minimum.x <= bounds->maximum.x && bounds->minimum.y <= bounds->maximum.y &&\n"
                          "\t\tbounds->minimum.z <= bounds->maximum.z;", "return bounds != NULL;"), "bounds"),
    "any-bsp-read": (("number != (real)(short)number || number < 0.0f ||", ""), "structure-bsp"),
    "zero-speed-read": (("&path->speed) && path->speed > 0.0f;", "&path->speed);"), "speed-duration"),
    "zero-duration-read": (("if (!(stage->duration > 0.0f) || ", "if ("), "speed-duration"),
    # a Glassed game given Royale's file
    "mode-ignored": (("\tif (royale_glassed())\n\t{\n\t\tfor", "\tif (FALSE)\n\t{\n\t\tfor"), "glassed-file"),
    # (Glassed's keys) never read
    "glassed-keys-skipped": (("if (section == _section_root && glassed && royale_config_glassed_key(key))",
                              "if (FALSE)"), "glassed-keys"),
    # a surge on a stage the file has not
    "surge-past-stages": (("\t\t\tif (index >= config->beam_stage_count)\n\t\t\t\treturn FALSE;\n", ""), "glassed-keys"),
    # (the land) its box never read
    "land-box-skipped": (("return royale_config_numbers(value, 2, glassed->land_maximum);", "return TRUE;"),
                         "glassed-keys"),
    # a corner cut through the land's middle let through
    "corner-past-middle": (("!(glassed->land_corners[2] > -middle_x - middle_y)", "FALSE"), "glassed-keys"),
    # Royale's hash taken over less of its config (as a changed struct would hash otherwise)
    "royale-hash-otherwise": (("for (index = 0; index < (unsigned long)sizeof(*config); index++)",
                               "for (index = 4; index < (unsigned long)sizeof(*config); index++)"), "royale-hash"),
    # a Glassed game's keys left out of its hash
    "glassed-keys-unhashed": (("for (index = 0; index < size; index++)", "for (index = 0; index < 0 * size; index++)"),
                              "royale-hash"),
    # (the beacons) never read
    "beacons-skipped": (('if (array && glassed && !strcmp(name, "beacon"))', "if (FALSE)"), "beacons"),
    # a ninth beacon taken: the file read past the count, the ninth table skipped as one not known (a fault that
    # writes nothing past the eight, so the case fails at its count check, not by what lies past the arrays)
    "ninth-beacon-read": (("if (glassed->beacon_count >= ROYALE_GLASSED_MAXIMUM_BEACONS)\n\t\t\t\t\tgoto fail;",
                           "if (glassed->beacon_count >= ROYALE_GLASSED_MAXIMUM_BEACONS)\n\t\t\t\t{\n"
                           "\t\t\t\t\tsection = _section_unknown;\n\t\t\t\t\tcontinue;\n\t\t\t\t}"),
                          "beacons", "a ninth beacon read"),
    # a beacon outside the play bounds let through: east or west, south or north, above or below
    "beacon-outside-read": (("beacon->x < config->bounds.minimum.x || beacon->x > config->bounds.maximum.x ||", ""),
                            "beacons", "a beacon east of the bounds read"),
    "beacon-outside-y-read": (("beacon->y < config->bounds.minimum.y || beacon->y > config->bounds.maximum.y ||", ""),
                              "beacons", "a beacon south of the bounds read"),
    "beacon-outside-z-read": (("beacon->z < config->bounds.minimum.z || beacon->z > config->bounds.maximum.z)", "FALSE)"),
                              "beacons", "a beacon above the bounds read"),
    # a beacon with no place let through
    "beacon-unplaced-read": (("if (!beacon_placed[index] || ", "if ("), "beacons"),
    # a beacon's place of the wrong kind let through
    "beacon-malformed-read": (("if (!royale_config_point(&value, &glassed->beacons[glassed->beacon_count - 1]))",
                               "if (!royale_config_point(&value, &glassed->beacons[glassed->beacon_count - 1]) && FALSE)"),
                              "beacons"),
    # the beacons hashed when there are none: every Glassed hash moves
    "beacons-hashed-always": (("unsigned long size = glassed->beacon_count > 0 ?", "unsigned long size = TRUE ?"),
                              "glassed-hash"),
    # the beacons never hashed: a file's beacons moved, the hash not
    "beacons-unhashed": (("unsigned long size = glassed->beacon_count > 0 ?", "unsigned long size = FALSE ?"),
                         "glassed-hash"),
}

LIMITS = ["ROYALE_MAXIMUM_FLIGHT_PATHS", "ROYALE_MAXIMUM_BEAM_STAGES", "ROYALE_MAXIMUM_LOOT_SPOTS",
          "ROYALE_MAXIMUM_POD_SPOTS", "ROYALE_MAXIMUM_BLOCKED_ENTRANCES", "ROYALE_GLASSED_MAXIMUM_BEACONS",
          "ROYALE_GLASSED_MAXIMUM_VEHICLES"]
STRUCTURES = ["royale_bounds", "royale_flight_path", "royale_beam_stage", "royale_loot_spot", "royale_glassed_vehicle",
              "royale_glassed_config", "royale_blocked_entrance", "royale_gulag_arena", "royale_map_config"]


def generated(fault=None):
    royale = read("port/linux/game/royale.h")
    body = read("port/linux/game/royale_config.c")
    body = re.sub(r'^#include [<"].*[>"]$', "", body, flags=re.M)
    body = body.replace('#include "royale_maps.inc"', "")
    if fault:
        body = mutated(body, *fault)
    head = "".join(re.search(r"^#define " + name + r" .*$", royale, re.M).group(0) + "\n" for name in LIMITS)
    head += enum_with(royale, "ROYALE_SIDE_NORTH = 0") + "\n" + enum_with(royale, "ROYALE_LOOT_COMMON = 0") + "\n"
    head += enum_with(royale, "ROYALE_BEAM_LINE = 0") + "\n"
    head += "\n".join(structure(royale, name) for name in STRUCTURES) + "\n"
    # (the built-in configs as the game has them: Royale's and Glassed's, tools/royale_maps.py's)
    head += "#include <math.h>\n#include <stddef.h>\n" + read("port/linux/game/royale_maps.inc") + "\n"
    return (("royale_config.inc", head + body),)


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("royale_config", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    fault, case, *message = NEGATIVE_CONTROLS[control]
    status, output = run(build("royale_config", generated(fault)), case)
    assert status == CHECK_FAILED, \
        f"royale_config with a fault ({control}) passed '{case}': the test cannot see it"
    assert not message or message[0] in output, \
        f"royale_config with a fault ({control}) failed '{case}' at another check than {message[0]!r}:\n{output}"
