"""The new host screens keep what the gametype editor keeps (gametype_editor_keep): on Host Server Setup
(host_server_setup_menu.inc) a Glassed or Duel gametype's SPECIAL MODE row shows its mode's name, and its left, right
and A leave the mode as it is (menu_functions.c's gametype_option_kept_name), while an offered mode still steps;
Glassed's rules tab has its SQUADS, GULAG, VEHICLES, COVENANT and MARINES rows (each ON on its flag's 0); the server
tab's MAP row shows Glassed's island and neither steps nor opens the map list (host_setup_map_kept), and does both for
another gametype; and Host Gametype Select (host_gametype_select_menu.inc) says Glassed's squads as the gametype's
rules do."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

FUNCTIONS = "port/linux/game/menu_functions.c"
SETUP = "port/linux/game/host_server_setup_menu.inc"
SELECT = "port/linux/game/host_gametype_select_menu.inc"
MAPS = "port/linux/game/host_map_select_menu.inc"
TABLE = "port/linux/game/menu_table.h"

# the MAP row's guard, in host_setup_step_row
MAP_GUARD = "\tcase HOST_SETUP_ROW_MAP:\n\t\tif (host_setup_map_kept())\n\t\t\treturn FALSE;\n"

CASES = ["glassed-mode", "duel-mode", "glassed-rows", "glassed-vehicles", "glassed-covenant", "glassed-marines", "map-and-limits",
         "map-before-apply", "team-play", "team-tab", "duel-rounds", "offered",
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
    "no-map-row": (SETUP, ("\t\thost_setup_row_add(HOST_SETUP_ROW_MAP, ",
                           "\t\tif (mode != _game_mode_glassed)\n\t\t\thost_setup_row_add(HOST_SETUP_ROW_MAP, "),
                   "map-and-limits"),
    # ... its help upstream's, of a map to browse
    "map-help-lost": (SETUP, ('host_setup_map_brought() ?\n\t\t\t"Glassed is always', 'FALSE ?\n\t\t\t"Glassed is always'),
                      "map-and-limits"),
    # ... every gametype's help the island's
    "map-help-for-all": (SETUP, ('host_setup_map_brought() ?\n\t\t\t"Glassed is always',
                                 'TRUE ?\n\t\t\t"Glassed is always'), "map-and-limits"),
    # the island not known as a map kept
    "map-not-kept": (SETUP, ("return variant && options && game_modes_variant_mode(variant, options) == "
                             "_game_mode_glassed;", "return FALSE;"), "map-and-limits"),
    # every gametype's map kept: the row stuck
    "map-always-kept": (SETUP, ("return variant && options && game_modes_variant_mode(variant, options) == "
                                "_game_mode_glassed;", "return TRUE;"), "map-and-limits"),
    # co-op's map kept by the gametype edited before it
    "map-kept-in-coop": (SETUP, ("hosting_cooperative() ? NULL : edit_variant()", "edit_variant()"), "map-and-limits"),
    # the MAP row's guard gone (upstream's row: Glassed's map stepped and browsed)
    "map-unguarded": (SETUP, (MAP_GUARD, "\tcase HOST_SETUP_ROW_MAP:\n"), "map-and-limits"),
    # ... for left and right alone
    "map-steps": (SETUP, (MAP_GUARD, MAP_GUARD.replace("kept()", "kept() && activate")), "map-and-limits"),
    # ... for A alone
    "map-list-opens": (SETUP, (MAP_GUARD, MAP_GUARD.replace("kept()", "kept() && !activate")), "map-and-limits"),
    # Glassed's map marked as a list to open
    "map-marked-as-list": (SETUP, ("host_setup_map_kept() ? MENU_TABLE_OPENS_PLAIN : MENU_TABLE_OPENS_LIST",
                                   "MENU_TABLE_OPENS_LIST"), "map-and-limits"),
    # ... or drawn with the arrows of a row that steps
    "map-arrows": (SETUP, ("host_setup_map_kept() ? MENU_TABLE_OPENS_PLAIN :", "host_setup_map_kept() ? MENU_TABLE_OPENS_NONE :"),
                   "map-and-limits"),
    # ... SPECIAL MODE's too
    "mode-arrows": (SETUP, ("options)))\n\t\t\t\tcell->opens = MENU_TABLE_OPENS_PLAIN;\n", "options)))\n\t\t\t\t;\n"),
                    "glassed-mode"),
    # ... every mode's without its arrows
    "no-mode-arrows": (SETUP, ("\t\t\tif (gametype_option_kept_name(option, gametype_option_value(option, variant, options)))\n"
                               "\t\t\t\tcell->opens", "\t\t\tcell->opens"), "offered"),
    # the MAP row free as soon as the copy is not Glassed, the island still shown
    "map-freed-early": (SETUP, ("return host_setup_map_brought() || glassed_island_hosting();",
                                "return host_setup_map_brought();"), "map-before-apply"),
    # ... the lobby's own map shown, locked, for a copy that is
    "map-shown-late": (SETUP, ("return host_setup_map_brought() ? GLASSED_ISLAND_LEVEL : game", "return game"),
                       "map-before-apply"),
    # ... what gives the host's map back not said
    "map-back-unsaid": (SETUP, ('host_setup_map_kept() ?\n\t\t\t"The Silent', 'FALSE ?\n\t\t\t"The Silent'), "map-before-apply"),
    # another gametype's step choosing the map it has
    "map-step-stays": (SETUP, ("ui_widget_port_multiplayer_map_choose(next)", "ui_widget_port_multiplayer_map_choose(cur)"),
                       "map-and-limits"),
    # ... and its A opening the gametypes
    "map-opens-gametypes": (SETUP, ("HOST_SETUP_MAP_SCREEN, widget_deleted", "HOST_MAP_GAMETYPE_SCREEN, widget_deleted"),
                            "map-and-limits"),
    # ... with a score to win
    "kills-for-glassed": (SETUP, ("else if (mode != _game_mode_glassed)", "else"), "map-and-limits"),
    # Duel's rounds said as kills
    "duel-kills": (SETUP, ("if (mode == _game_mode_duel)", "if (FALSE)"), "map-and-limits"),
    # TEAM PLAY offered on every Slayer gametype (upstream's rows): Glassed and Duel made Slayer
    "teams-offered": (SETUP, ("if (variant->universal_variant.teams || !gametype_free_for_all_only(options))", "if (1)"),
                      "team-play"),
    # ... gone from one on teams already: no way back
    "teams-stuck": (SETUP, ("if (variant->universal_variant.teams || !gametype", "if (!gametype"), "team-play"),
    # ... gone from every gametype
    "teams-for-none": (FUNCTIONS, ("return options->mode == _game_mode_glassed || options->mode == _game_mode_duel;",
                                   "return TRUE;"), "team-play"),
    # ... Duel not known as free for all
    "duel-on-teams": (FUNCTIONS, ("_game_mode_glassed || options->mode == _game_mode_duel;", "_game_mode_glassed;"),
                      "team-play"),
    # the editor's OK on TEAM PLAY's own screen
    "teams-saved": (FUNCTIONS, ("if (edit_variant()->game_engine_index == game_engine_slayer && gametype_free",
                                'if (named(list, "oce_mode_spinner", 0) && gametype_free'), "team-play"),
    # ... another engine's teams taken off
    "oddball-teams-lost": (FUNCTIONS, ("if (edit_variant()->game_engine_index == game_engine_slayer && gametype_free",
                                       "if (gametype_free"), "team-play"),
    # FRIENDLY FIRE offered to Glassed, where it does nothing
    "friendly-fire-shown": (SETUP, ("\t\tif (mode == _game_mode_glassed)\n\t\t\tbreak;\n", ""), "team-tab"),
    # ... and to no gametype
    "friendly-fire-gone": (SETUP, ("\t\tif (mode == _game_mode_glassed)\n\t\t\tbreak;\n", "\t\tbreak;\n"), "team-tab"),
    # ... gone by the gametype's mode alone, on teams too
    "friendly-fire-by-name": (SETUP, ("\t\tif (mode == _game_mode_glassed)\n\t\t\tbreak;\n",
                                      "\t\tif (options->mode == _game_mode_glassed)\n\t\t\tbreak;\n"), "team-tab"),
    # ... and nothing said of squad-mates
    "mates-unsaid": (SETUP, (' Squad-mates can hurt"\n\t\t\t\t" each other."', '"'), "team-tab"),
    # Duel's rounds on the kills' list: 3 shown as 5
    "rounds-as-kills": (SETUP, ('"ROUNDS TO WIN", "duel_rounds_spinner"', '"ROUNDS TO WIN", "kills_to_win_spinner"'),
                        "duel-rounds"),
    # ... a number off its list shown as the nearest
    "rounds-nearest": (FUNCTIONS, ('if (!strncmp(option->spinner, "duel_rounds_spinner", WIDGET_NAME_LENGTH))', "if (0)"),
                       "duel-rounds"),
    # ... the kills' row on the rounds' list
    "kills-as-rounds": (SETUP, ('"KILLS TO WIN", "kills_to_win_spinner"', '"KILLS TO WIN", "duel_rounds_spinner"'),
                        "duel-rounds"),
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
           "gl_marines", "team_play", "kills_to_win", "duel_rounds")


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
        re.search(r"^#define PASSWORD_LENGTH .*$", functions, re.M).group(0),
        enum_with(functions, "_multiplayer_mode_host_internet"),
        enum_with(source(TABLE), "MENU_TABLE_OPENS_PAGE"),
        re.search(r"^#define HOST_MAP_GAMETYPE_SCREEN .*$", source(MAPS), re.M).group(0),
        re.search(r"^#define HOST_SETUP_MAP_SCREEN .*$", setup, re.M).group(0),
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
        "gametype_option_kept_name", "gametype_free_for_all_only", "gametype_glassed_squads_text",
        "gametype_option_text_ours", "gametype_options_save"))
    screens = "\n\n".join([function(setup, name) for name in (
        "host_setup_map_brought", "host_setup_map_kept", "host_setup_map_level", "host_setup_tab_available", "host_setup_row_add", "host_setup_coop_mode_any",
        "host_setup_rows_build",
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


def panel_faults(code):
    """the panel's picture and mission are the map the row shows, not the lobby's"""
    return code.count("host_setup_map_level()") != 2 or "game->map.name" in code


def test_panel_shows_the_rows_map():
    code = function(source(SETUP), "pc_menu_host_setup_value")
    assert not panel_faults(code)
    assert panel_faults(mutated(code, "char const *map = host_setup_map_level();", "char const *map = game->map.name;"))
