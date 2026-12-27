"""The real Royale map config reader (port/linux/game/royale_config.c): a good file reads; a value out of range (an
infinity or a NaN, a box upside down, a structure BSP the scenario cannot have, a speed or a beam stage's duration of
nothing) refuses the whole file, so no machine plays a broken map; a Glassed game reads Glassed's own file, and its own
keys (a ring, its surges, the gulag's closing surge) beside a map config Royale's reader would make; Royale's b30 hashes
as master's; Glassed's beacons (up to eight, each placed inside the play bounds) read, Royale's reader skipping them,
Glassed's shipped b30 places three, and with them taken out hashes as before they were read (up to its vehicles'
spots, which test_royale_vehicles.py takes); its Covenant's squads (up to sixteen, each an encounter by name and a loot spot of the
file's it guards) read, Royale's reader skipping them, and the file before them hashes as it shipped with its
vehicles; its Marines (one table: an encounter by name, the squad of the file's they fight, the fight's start radius
and the AI's share of damage) read, Royale's reader skipping them, and the file before them hashes as it shipped with
its squads; its boss (one table: an encounter by name, no squad's or the Marines', and the prize's loot tier) read,
Royale's reader skipping it, and the file before it hashes as it shipped with its Marines; its sealed doors (on a
blocked box: the sides glowing by name and the line, each once, the line 1 to 23 printable letters and only with a
glow) read, Royale's reader skipping them, the shipped b30 glowing on the three sides a player reaches, and left out of
the hash (each machine's own); its fire (one table of eight numbers, each once and within its limits) read, Royale's
reader skipping it, the file before it hashing as it shipped with its boss, and the shipped stages' order kept: the most
the fire rises to is no more than the last surge's damage; its gulag's waits (two lists and a number) read, and left out
of the hash (the host's alone)."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, mutated, read, run, structure  # noqa: E402

CASES = ["good", "not-finite", "bounds", "structure-bsp", "speed-duration", "stage-order", "glassed-file", "glassed-keys",
         "royale-hash", "beacons", "glassed-hash", "covenant", "covenant-hash", "marines", "marines-hash",
         "boss", "boss-hash", "doors", "doors-hash", "fire", "fire-hash", "fire-shipped-order",
         "gulag-waits"]

# a check taken out, the case that must catch it, and (where given) the check's message it must fail at
NEGATIVE_CONTROLS = {
    "infinity-read": (("number - number != 0.0 || ", ""), "not-finite"),
    "upside-down-read": (("return bounds->minimum.x <= bounds->maximum.x && bounds->minimum.y <= bounds->maximum.y &&\n"
                          "\t\tbounds->minimum.z <= bounds->maximum.z;", "return bounds != NULL;"), "bounds"),
    "any-bsp-read": (("number != (real)(short)number || number < 0.0f ||", ""), "structure-bsp"),
    "zero-speed-read": (("&path->speed) && path->speed > 0.0f;", "&path->speed);"), "speed-duration"),
    "zero-duration-read": (("if (!(stage->duration > 0.0f) || ", "if ("), "speed-duration"),
    # the fire let go back, within a stage or between two
    "fire-goes-back-read": (("if (stage->end < stage->start || (index > 0 && stage->start < config->beam_stages[index - 1].end))",
                             "if (FALSE)"), "stage-order"),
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
    # (the Covenant's squads) never read: the shipped Marines then fight no squad of the file's, which refuses it
    "covenant-skipped": (('if (array && glassed && !strcmp(name, "covenant"))', "if (FALSE)"), "covenant",
                         "the shipped b30 refused"),
    # a seventeenth squad taken, its table skipped (nothing written past the sixteen)
    "seventeenth-squad-read": (("if (glassed->covenant_count >= ROYALE_GLASSED_MAXIMUM_COVENANT)\n\t\t\t\t\tgoto fail;",
                                "if (glassed->covenant_count >= ROYALE_GLASSED_MAXIMUM_COVENANT)\n\t\t\t\t{\n"
                                "\t\t\t\t\tsection = _section_unknown;\n\t\t\t\t\tcontinue;\n\t\t\t\t}"),
                               "covenant", "a seventeenth squad read"),
    # a squad short of a key let through
    "squad-keys-unchecked": (("\t\tif (covenant_keys[index] != (FLAG(_covenant_key_encounter) | FLAG(_covenant_key_loot)))\n"
                              "\t\t\treturn FALSE;\n", ""), "covenant", "a squad with no encounter read"),
    # a key given twice let through
    "squad-key-twice-read": (("if (bit == NONE || TEST_FLAG(*keys, bit))", "if (bit == NONE)"), "covenant",
                             "an encounter given twice read"),
    # a key not known let through
    "squad-unknown-key-read": (("if (bit == NONE || TEST_FLAG(*keys, bit))\n\t\treturn FALSE;",
                                "if (bit == NONE)\n\t\treturn TRUE;\n\tif (TEST_FLAG(*keys, bit))\n\t\treturn FALSE;"),
                               "covenant", "a squad's unknown key read"),
    # a name of nothing, or of other letters, let through
    "empty-name-read": (("if (!value->is_string || value->count != 1 || !name[0])",
                         "if (!value->is_string || value->count != 1)"), "covenant", "an empty name read"),
    "any-letter-read": (("|| character == '_'))", "|| TRUE))"), "covenant", "a name with a dash read"),
    # one encounter listed by two squads let through
    "encounter-twice-read": (("\t\t\tif (!strcmp(glassed->covenant[other].encounter, covenant->encounter))\n"
                              "\t\t\t\treturn FALSE;\n", ""), "covenant", "an encounter listed twice read"),
    # a squad guarding no loot spot let through; one matched on its x and y alone
    "unguarded-read": (("\t\tif (!guarded)\n\t\t\treturn FALSE;\n", ""), "covenant", "a squad's loot moved east read"),
    "loot-height-ignored": ((" && spot->z == covenant->loot.z)", ")"), "covenant", "a squad's loot moved up read"),
    # the squads hashed when there are none: 6c's shipped b30 hashes otherwise
    "covenant-hashed-always": (("glassed->covenant_count > 0 ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, "
                                "marines_count) : 0", "TRUE ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, "
                                "marines_count) : 0"), "covenant-hash", "Glassed's b30 before its squads hashes to"),
    # the squads never hashed
    "covenant-unhashed": (("glassed->covenant_count > 0 ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, "
                           "marines_count) : 0", "FALSE ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, "
                           "marines_count) : 0"), "covenant-hash", "a squad left out of the hash"),
    # the vehicles' part of the hash run on over the squads' (as before they were read): 6c's file hashes otherwise
    "vehicles-hashed-past": (("(unsigned long)offsetof(struct royale_glassed_config, covenant_count) : 0;",
                              "(unsigned long)sizeof(*glassed) : 0;"), "covenant-hash",
                             "Glassed's b30 before its squads hashes to"),
    # (the Marines) never read
    "marines-skipped": (('if (array && glassed && !strcmp(name, "marines"))', "if (FALSE)"), "marines",
                        "the shipped Marines read as"),
    # a second table taken, its keys skipped
    "second-marines-read": (("if (glassed->marines_count >= ROYALE_GLASSED_MAXIMUM_MARINES)\n\t\t\t\t\tgoto fail;",
                             "if (glassed->marines_count >= ROYALE_GLASSED_MAXIMUM_MARINES)\n\t\t\t\t{\n"
                             "\t\t\t\t\tsection = _section_unknown;\n\t\t\t\t\tcontinue;\n\t\t\t\t}"),
                            "marines", "a second table read"),
    # the Marines short of a key let through
    "marines-keys-unchecked": (("\t\tif (marines_keys[index] != FLAG(NUMBER_OF_MARINES_KEYS) - 1)\n\t\t\treturn FALSE;\n",
                                ""), "marines", "Marines with no encounter read"),
    # a key given twice let through
    "marines-key-twice-read": (("if (bit == NONE || (*keys & FLAG(bit)) != 0)\n\t\treturn FALSE;\n\t*keys |= FLAG(bit);\n"
                               "\tif (bit == _marines_key_start_radius)",
                               "if (bit == NONE)\n\t\treturn FALSE;\n\t*keys |= FLAG(bit);\n\tif (bit == _marines_key_start_radius)"),
                              "marines", "a radius given twice read"),
    # a squad the file does not list let through as the one fought
    "marines-unfought-read": (("\t\tif (!fought)\n\t\t\treturn FALSE;\n", ""), "marines",
                              "a squad the file does not list read"),
    # Marines on a squad's own encounter let through (one encounter on two teams)
    "marines-on-squad-read": (("\t\t\tif (!strcmp(glassed->covenant[other].encounter, marines->encounter))\n"
                               "\t\t\t\treturn FALSE;\n", ""), "marines", "Marines on a squad's encounter read"),
    # the radius's bounds loosened
    "radius-zero-read": (("marines->start_radius > 0.0f", "marines->start_radius >= 0.0f"), "marines",
                         "a radius of 0 read"),
    "radius-unbounded": (("marines->start_radius <= ROYALE_CONFIG_MARINES_RADIUS_LIMIT", "TRUE"), "marines",
                         "a radius past 200 read"),
    # the damage's share past the whole let through
    "damage-unbounded": (("marines->ai_damage <= 1.0f", "TRUE"), "marines", "a damage past the whole read"),
    # the Marines hashed when there are none: 7c's shipped b30 hashes otherwise
    "marines-hashed-always": (("glassed->marines_count > 0 ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, boss_count) : 0",
                               "TRUE ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, boss_count) : 0"), "marines-hash",
                              "Glassed's b30 before its Marines hashes to"),
    # the Marines never hashed
    "marines-unhashed": (("glassed->marines_count > 0 ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, boss_count) : 0",
                          "FALSE ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, boss_count) : 0"), "marines-hash",
                         "the Marines left out of the hash"),
    # (the boss) skipped, a second one read, its keys unchecked, a key twice, on a squad's or the Marines' encounter
    "boss-skipped": (('if (array && glassed && !strcmp(name, "boss"))', "if (FALSE)"), "boss"),
    "second-boss-read": (("if (glassed->boss_count >= ROYALE_GLASSED_MAXIMUM_BOSSES)\n\t\t\t\t\tgoto fail;",
                          "if (glassed->boss_count >= ROYALE_GLASSED_MAXIMUM_BOSSES)\n\t\t\t\t{\n"
                          "\t\t\t\t\tsection = _section_unknown;\n\t\t\t\t\tcontinue;\n\t\t\t\t}"),
                         "boss", "a second boss read"),
    "boss-keys-unchecked": (("\t\tif (boss_keys[index] != FLAG(NUMBER_OF_BOSS_KEYS) - 1)\n\t\t\treturn FALSE;\n", ""),
                            "boss", "a boss with no encounter read"),
    "boss-key-twice-read": (("if (bit == NONE || (*keys & FLAG(bit)) != 0)\n\t\treturn FALSE;\n\t*keys |= FLAG(bit);\n"
                             "\tif (bit == _boss_key_prize)",
                             "if (bit == NONE)\n\t\treturn FALSE;\n\t*keys |= FLAG(bit);\n\tif (bit == _boss_key_prize)"),
                            "boss", "a prize given twice read"),
    "boss-on-squad-read": (("\t\t\tif (!strcmp(glassed->covenant[other].encounter, boss->encounter))\n\t\t\t\treturn FALSE;\n",
                            ""), "boss", "a boss on a squad's encounter read"),
    "boss-on-marines-read": (("\t\t\tif (!strcmp(glassed->marines[other].encounter, boss->encounter))\n\t\t\t\treturn FALSE;\n",
                              ""), "boss", "a boss on the Marines' encounter read"),
    "boss-hashed-always": (("glassed->boss_count > 0 ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, fire_count)",
                            "TRUE ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, fire_count)"), "boss-hash",
                           "Glassed's b30 before its boss hashes to"),
    "boss-unhashed": (("glassed->boss_count > 0 ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, fire_count)",
                       "FALSE ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, fire_count)"), "boss-hash",
                      "the boss left out of the hash"),
    # (the sealed doors) never read
    "doors-skipped": (('else if (section == _section_blocked && glassed && (!strcmp(key, "glow") || '
                       '!strcmp(key, "sealed_line")))', "else if (FALSE)"), "doors", "the shipped door read as"),
    # a side no player reaches drawn (the south, which faces the ramp down to the tunnels)
    "door-unreached-side-drawn": (("door->sides |= FLAG(side);", "door->sides |= FLAG(side) | FLAG(ROYALE_SIDE_SOUTH);"),
                                  "doors", "the shipped door's sides read as"),
    # the reader taking a wrong type: a line of a list of strings
    "door-line-list-read": (("if (value->count != 1 || !value->strings[0][0])", "if (!value->strings[0][0])"), "doors",
                            "a line of two strings read"),
    # a glow's unknown side (a number among names) skipped rather than refused
    "door-side-unknown-skipped": (("\t\t\tif (side == NONE || TEST_FLAG(door->sides, side))\n\t\t\t\treturn FALSE;",
                                   "\t\t\tif (side == NONE)\n\t\t\t\tcontinue;\n\t\t\tif (TEST_FLAG(door->sides, side))\n"
                                   "\t\t\t\treturn FALSE;"), "doors", "a glow with a number among its sides read"),
    # an over-long line taken
    "door-line-long-read": (("if (index >= ROYALE_GLASSED_DOOR_LINE_LENGTH || character < ' ' || character > '~')",
                             "if (character < ' ' || character > '~')"), "doors", "a line of 24 read"),
    # a key given twice taken
    "door-key-twice-read": (("\tif (TEST_FLAG(door_keys[glassed->door_count - 1], bit))\n\t\treturn FALSE;\n", ""), "doors",
                            "a glow given twice read"),
    # a line with no glow taken
    "door-line-alone-read": (("\t\tif (!glassed->doors[index].sides)\n\t\t\treturn FALSE;\n", ""), "doors",
                             "a line with no glow read"),
    # the doors hashed: every Glassed b30 hash moves with them
    "doors-hashed": (("glassed->fire_count > 0 ?\n\t\t(unsigned long)offsetof(struct royale_glassed_config, door_count)",
                      "glassed->fire_count > 0 ?\n\t\t(unsigned long)sizeof(*glassed)"), "doors-hash",
                     "Glassed's b30 with its door hashes to"),
    # (the fire) never read
    "fire-skipped": (('if (!array && glassed && !strcmp(name, "fire"))', "if (FALSE)"), "fire",
                     "the shipped fire read as"),
    # a key given twice let through
    "fire-key-twice-read": (("if (bit == NUMBER_OF_FIRE_KEYS || TEST_FLAG(*keys, bit))", "if (bit == NUMBER_OF_FIRE_KEYS)"),
                            "fire", "a key given twice read"),
    # a table short of a key let through
    "fire-missing-key-read": (("\t\tif (fire_keys != FLAG(NUMBER_OF_FIRE_KEYS) - 1)\n\t\t\treturn FALSE;\n", ""), "fire",
                              "a fire with no cool_seconds read"),
    # the most reached before the rise starts
    "fire-top-before-rise-read": (("fire->top_seconds > fire->rise_seconds &&", "fire->top_seconds > 0.0f &&"), "fire",
                                  "a top before the rise read"),
    # the fire never hashed
    "fire-unhashed": (("glassed->fire_count > 0 ?", "FALSE ?"), "fire-hash", "the fire left out of the hash"),
    # the fire's bytes hashed with no table: every file with none moves
    "fire-count-hashed-without-table": (("glassed->fire_count > 0 ?", "TRUE ?"), "fire-hash",
                                        "Glassed's b30 before its fire hashes to"),
    # a wait that grows as the match goes on let through
    "rising-list-read": (("\t\tif (index > 0 && value->numbers[index] > value->numbers[index - 1])\n\t\t\treturn FALSE;\n", ""),
                         "gulag-waits", "a rising list read"),
    # a wait of nothing let through
    "zero-wait-read": (("if (!(value->numbers[index] > 0.0f))", "if (value->numbers[index] < 0.0f)"), "gulag-waits",
                       "a wait of 0 read"),
    # the waits hashed: the shipped file's number moves with them
    "waits-hashed": (("\t/* (FNV-1a, on from the map config's) */\n",
                      "\tfor (index = (unsigned long)offsetof(struct royale_glassed_config, gulag_wait_count);\n"
                      "\t\tindex < (unsigned long)sizeof(*glassed); index++)\n"
                      "\t\thash = ((hash ^ bytes[index]) * 16777619UL) & 0xFFFFFFFFUL;\n"), "gulag-waits",
                     "the gulag's waits hashed"),
    # (the shipped file) the most the fire rises to past the last surge's damage
    "top-share-huge": (('"top_share = 2.0 ', '"top_share = 4.0 '), "fire-shipped-order", "the fire rises to"),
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


def generated(fault=None):
    royale = read("port/linux/game/royale.h")
    body = read("port/linux/game/royale_config.c")
    body = re.sub(r'^#include [<"].*[>"]$', "", body, flags=re.M)
    body = body.replace('#include "royale_maps.inc"', "")
    maps = read("port/linux/game/royale_maps.inc")
    if fault and fault[0] in body:
        body = mutated(body, *fault)
    elif fault:
        maps = mutated(maps, *fault)
    head = "".join(re.search(r"^#define " + name + r" .*$", royale, re.M).group(0) + "\n" for name in LIMITS)
    head += enum_with(royale, "ROYALE_SIDE_NORTH = 0") + "\n" + enum_with(royale, "ROYALE_LOOT_COMMON = 0") + "\n"
    head += enum_with(royale, "ROYALE_BEAM_LINE = 0") + "\n"
    head += "\n".join(structure(royale, name) for name in STRUCTURES) + "\n"
    # (the built-in configs as the game has them: Royale's and Glassed's, tools/royale_maps.py's)
    head += "#include <math.h>\n#include <stddef.h>\n" + maps + "\n"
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
