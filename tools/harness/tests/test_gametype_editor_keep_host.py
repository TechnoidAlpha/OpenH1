"""The new host screens keep what the gametype editor keeps (gametype_editor_keep): on Host Server Setup
(host_server_setup_menu.inc) a Glassed or Duel gametype's SPECIAL MODE row shows its mode's name, and its left, right
and A leave the mode as it is (menu_functions.c's gametype_option_kept_name), while an offered mode still steps;
Glassed's rules tab has its SQUADS, GULAG, VEHICLES, COVENANT and MARINES rows (each ON on its flag's 0); and Host Gametype Select (host_gametype_select_menu.inc) says
Glassed's squads as the gametype's rules do."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

FUNCTIONS = "port/linux/game/menu_functions.c"
SETUP = "port/linux/game/host_server_setup_menu.inc"
SELECT = "port/linux/game/host_gametype_select_menu.inc"

CASES = ["glassed-mode", "duel-mode", "glassed-rows", "glassed-vehicles", "glassed-covenant", "glassed-marines", "map-and-limits",
         "offered",
         "select"]

# a fault in the code, and the case that must catch it
NEGATIVE_CONTROLS = {
    # (upstream's row: a press sets an offered mode, Glassed's lost)
    "mode-stepped": (SETUP, ("\t\tif (gametype_option_kept_name(option, gametype_option_value(option, variant, "
                             "options)))\n\t\t\treturn FALSE;\n", ""), "glassed-mode"),
    # (upstream's text: the nearest offered mode, ROYALE or NONE)
    "name-lost": (SETUP, ("if (!gametype_option_text_ours(option, gametype_option_value(option, variant, options), "
                          "text, sizeof(text)))", "if (1)"), "glassed-mode"),
    # Duel's mode not known as one kept
    "duel-unnamed": (FUNCTIONS, ('\tcase _game_mode_duel: return "DUEL";\n', ""), "duel-mode"),
    # an offered mode kept too: its row stuck
    "royale-kept": (FUNCTIONS, ('\tcase _game_mode_duel: return "DUEL";\n',
                                '\tcase _game_mode_duel: return "DUEL";\n\tcase _game_mode_royale: return "ROYALE";\n'),
                    "offered"),
    # Glassed's rules tab without its rows
    "no-glassed-rows": (SETUP, ("else if (options->mode == _game_mode_glassed)",
                                "else if (options->mode == NUMBER_OF_GAME_MODES)"), "glassed-rows"),
    # Glassed without its MAP row
    "no-map-row": (SETUP, ("\t\tif (mode == _game_mode_glassed)\n\t\t{\n\t\t\thost_setup_row_add(HOST_SETUP_ROW_MAP",
                           "\t\tif (FALSE)\n\t\t{\n\t\t\thost_setup_row_add(HOST_SETUP_ROW_MAP"), "map-and-limits"),
    # ... with a score to win
    "kills-for-glassed": (SETUP, ("else if (mode != _game_mode_glassed)", "else"), "map-and-limits"),
    # Duel's rounds said as kills
    "duel-kills": (SETUP, ("if (mode == _game_mode_duel)", "if (FALSE)"), "map-and-limits"),
    # SPECIAL MODE's help of modes its row cannot step to
    "help-offers-modes": (SETUP, ("\t\t\toptions->mode == _game_mode_glassed ?\n", "\t\t\tFALSE ?\n"), "map-and-limits"),
    # solos said as squads
    "solos-as-squads": (FUNCTIONS, ('glassed_squad == 1 ? "SOLOS" : "SQUADS OF TWO"', '"SQUADS OF TWO"'),
                        "glassed-rows"),
    # Glassed's rules tab without its VEHICLES row
    "no-vehicles-row": (SETUP, ('\t\t\thost_setup_row_add(HOST_SETUP_ROW_OPTION, "VEHICLES", "gl_vehicles_spinner",\n'
                                '\t\t\t\t"Put three Warthogs and three Ghosts on the island, at spots drawn for each match.", '
                                '0, 0);\n', ""), "glassed-vehicles"),
    # the vehicles' byte said as the gulag's: 0, the default, shown OFF
    "vehicles-said-backwards": (SETUP, ('!strcmp(s, "vehicle_riding_spinner"))\n\t\tsnprintf(out, size, "%s", val ? '
                                        '"ON" : "OFF");\n\telse if (!strcmp(s, "shields_spinner") || '
                                        '!strcmp(s, "gl_vehicles_spinner") || !strcmp(s, "gl_covenant_spinner") ||',
                                        '!strcmp(s, "vehicle_riding_spinner") || !strcmp(s, "gl_vehicles_spinner"))\n'
                                        '\t\tsnprintf(out, size, "%s", val ? "ON" : "OFF");\n'
                                        '\telse if (!strcmp(s, "shields_spinner") || !strcmp(s, "gl_covenant_spinner") ||'),
                                "glassed-vehicles"),
    # the COVENANT row said the wrong way round, as above
    "covenant-said-backwards": (SETUP, ('!strcmp(s, "vehicle_riding_spinner"))\n\t\tsnprintf(out, size, "%s", val ? '
                                        '"ON" : "OFF");\n\telse if (!strcmp(s, "shields_spinner") || '
                                        '!strcmp(s, "gl_vehicles_spinner") || !strcmp(s, "gl_covenant_spinner") ||',
                                        '!strcmp(s, "vehicle_riding_spinner") || !strcmp(s, "gl_covenant_spinner"))\n'
                                        '\t\tsnprintf(out, size, "%s", val ? "ON" : "OFF");\n'
                                        '\telse if (!strcmp(s, "shields_spinner") || !strcmp(s, "gl_vehicles_spinner") ||'),
                                "glassed-covenant"),
    # the row's values the wrong way round: a press leaves the byte as it is
    "vehicles-stuck": (FUNCTIONS, ('FLAG(_glassed_left_out_vehicles_bit),\n\t\t2, { TRUE, FALSE }',
                                   'FLAG(_glassed_left_out_vehicles_bit),\n\t\t2, { FALSE, FALSE }'), "glassed-vehicles"),
    # Glassed's rules tab without its COVENANT row
    "no-covenant-row": (SETUP, ('\t\t\thost_setup_row_add(HOST_SETUP_ROW_OPTION, "COVENANT", "gl_covenant_spinner",\n'
                                '\t\t\t\t"Put three to five squads of the campaign\'s Covenant on the island, by the number '
                                'of players, guarding"\n\t\t\t\t" loot. Two Hunters hold the middle: kill both for a prize. '
                                'OFF takes them out too.", 0, 0);\n', ""), "glassed-covenant"),
    # Glassed's GULAG said as Royale's
    "gulag-of-royale": (SETUP, ('"Your first death sends you to a 1v1 in the gulag. Win and you go back. It closes at the '
                                'third surge."', '"Give eliminated players a 1v1 second chance in the Gulag."'),
                        "map-and-limits"),
    # the Covenant's row on the vehicles' flag: a press turns the vehicles off
    "covenant-on-vehicles": (FUNCTIONS, ('FLAG(_glassed_left_out_covenant_bit),\n\t\t2,',
                                         'FLAG(_glassed_left_out_vehicles_bit),\n\t\t2,'), "glassed-covenant"),
    # Glassed's rules tab without its MARINES row
    "no-marines-row": (SETUP, ('\t\t\thost_setup_row_add(HOST_SETUP_ROW_OPTION, "MARINES", "gl_marines_spinner",\n', '\t\t\tif (0) host_setup_row_add(HOST_SETUP_ROW_OPTION, "MARINES", "gl_marines_spinner",\n'), "glassed-marines"),
    # the MARINES row said the wrong way round: 0, the default, shown OFF
    "marines-said-backwards": (SETUP, (' ||\n\t\t!strcmp(s, "gl_marines_spinner"))\n\t\tsnprintf(out, size, "%s", val ? "OFF" : "ON");',
                                       ')\n\t\tsnprintf(out, size, "%s", val ? "OFF" : "ON");\n'
                                       '\telse if (!strcmp(s, "gl_marines_spinner"))\n\t\tsnprintf(out, size, "%s", val ? "ON" : "OFF");'),
                               "glassed-marines"),
    # the Marines' row on the Covenant's flag: a press turns the Covenant off
    "marines-on-covenant": (FUNCTIONS, ('FLAG(_glassed_left_out_marines_bit),\n\t\t2,',
                                        'FLAG(_glassed_left_out_covenant_bit),\n\t\t2,'), "glassed-marines"),
    # a flag's row set as a whole byte: a press clears the other flag
    "flag-as-byte": (FUNCTIONS, ('\t\t\to[option->offset] |= (byte)option->argument;',
                                 '\t\t\to[option->offset] = (byte)option->argument;'), "glassed-covenant"),
    # the gametype list's Glassed read as free for all
    "select-free-for-all": (SELECT, ("\t\t\telse if (game_modes_variant_mode(&variant, &options) == _game_mode_glassed)\n"
                                     "\t\t\t\tteam_text = gametype_glassed_squads_text(options.glassed_squad);\n", ""),
                            "select"),
}

# the options the rows read: the game's own entries of menu_functions.c's gametype_options
OPTIONS = ("oce_mode", "oce_hardcore", "br_bleed", "br_revive", "br_gulag", "gl_squad", "gl_vehicles", "gl_covenant",
           "gl_marines")


def source(relative):
    return read(relative).replace("\r\n", "\n")


def generated(fault=None):
    functions, setup, select = source(FUNCTIONS), source(SETUP), source(SELECT)
    engine = source("source/game/game_engine.h")
    types = "\n\n".join([
        enum_with(engine, "_game_variant_draw_object_in_motion_sensor_bit"),
        enum_with(engine, "game_engine_ctf"),
        enum_with(engine, "_radar_players_none"),
        enum_with(engine, "_loadout_custom"),
        enum_with(engine, "NUMBER_OF_VARIANT_VEHICLES"),
        enum_with(engine, "_game_mode_glassed"),
        enum_with(engine, "_glassed_left_out_vehicles_bit"),
        enum_with(functions, "_option_option_byte"),
        structure(functions, "gametype_option"),
        re.search(r"^#define WIDGET_NAME_LENGTH .*$", functions, re.M).group(0),
        re.search(r"^#define VEHICLE_PRESET_PC .*$", functions, re.M).group(0),
        re.search(r"^#define VEHICLE_PRESET_CUSTOM .*$", functions, re.M).group(0),
        re.search(r"^#define HOST_SETUP_MAX_ROWS .*$", setup, re.M).group(0),
        enum_with(setup, "HOST_SETUP_TAB_SERVER"),
        enum_with(setup, "HOST_SETUP_ROW_HEADING"),
        structure(setup, "host_setup_row"),
        re.search(r"^static struct\n\{.*?^\} host_setup;", setup, re.M | re.S).group(0),
    ]) + "\n"
    table = functions[functions.index("static struct gametype_option const gametype_options[] ="):]
    entries = [re.search(r'\{ "' + name + r'_spinner",.*?\} \},', table, re.S).group(0) for name in OPTIONS]
    ours = "\n\n".join(function(functions, name) for name in (
        "gametype_option_named", "gametype_option_value", "gametype_option_value_set", "gametype_option_index",
        "gametype_option_kept_name", "gametype_glassed_squads_text", "gametype_option_text_ours"))
    screens = "\n\n".join([function(setup, name) for name in (
        "host_setup_tab_available", "host_setup_row_add", "host_setup_coop_mode_any", "host_setup_rows_build",
        "host_setup_option_text", "host_setup_is_heading", "host_setup_cell", "host_setup_step_row")] +
        [function(select, "pc_menu_host_gt_value")])
    code = {
        FUNCTIONS: "static struct gametype_option const gametype_options[] =\n{\n\t" + "\n\t".join(entries) + "\n};\n\n" +
        ours,
        SETUP: screens,
    }
    if fault:
        where, change, _ = NEGATIVE_CONTROLS[fault]
        key = FUNCTIONS if where == FUNCTIONS else SETUP
        code[key] = mutated(code[key], *change)
    return (("under_test_types.inc", types), ("under_test.inc", code[FUNCTIONS] + "\n\n" + code[SETUP] + "\n"))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("gametype_editor_keep_host", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    case = NEGATIVE_CONTROLS[control][2]
    status, output = run(build("gametype_editor_keep_host", generated(control)), case)
    assert status == CHECK_FAILED, \
        f"gametype_editor_keep_host with a fault ({control}) passed '{case}': the test cannot see it"
