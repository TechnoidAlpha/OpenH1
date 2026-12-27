"""Glassed's one map, The Silent Cartographer (port/linux/game/glassed_island.c): picking Glassed in the menus sets
the lobby's map to the island and any other gametype gives the host's own back; a map picked while it is Glassed waits
for the next gametype; a machine without b30.map is told, and nothing changes; co-op, Royale and debug.network_test are
left alone; the lobby after a match is on the host's own map, not co-op's level; an MCC map is checked once and kept; a
rotation's entry, a host's playlist and host_map take the island with Glassed only, and say why not; with Glassed and
Duel off nothing moves; and the lobby's words for Glassed and Duel. The choosers, the rotation's check, the host's
change and the lobby set up after a match are the game's own."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, enum_with, function, mutated, read, run, structure  # noqa: E402

ISLAND = "port/linux/game/glassed_island.c"
CHOOSERS = "source/interface/ui_widget_event_handler_functions.c"
ROTATION = "port/linux/src/server_rotation.c"
GAMETYPES = "port/linux/game/server_gametypes.c"
HOST = "port/linux/game/network_host_game.c"
LOBBY = "port/linux/game/lobby_menu.inc"
ENGINE = "source/game/game_engine.c"
SERVER = "source/networking/network_server_manager.c"
WIDGET = "source/interface/ui_widget.c"
CONTROLS = "port/linux/game/host_controls_menu.inc"
DIRECTOR = "port/linux/game/server_director.c"

CASES = ["pick", "map-back", "map-while-glassed", "others-untouched", "both-off", "lobby-after", "played-again", "mcc-map", "lists",
         "playlist", "no-island", "setup", "setting-changed", "test-setting", "rotation", "host-map", "host-map-first", "host-map-legacy",
         "lobby-words"]

# a fault in the code, the case that must catch it, and the message of the check it must fail at
NEGATIVE_CONTROLS = {
    # Glassed on whatever map the lobby has
    "stays-on-the-map": ((ISLAND, "return on_island ? _glassed_island_map_kept : _glassed_island_map_put;",
                          "return _glassed_island_map_kept;"), "pick", "Glassed on"),
    # the server's map changed and not the next round's
    "next-round-elsewhere": ((ISLAND, "\tmain_set_multiplayer_map_name(level);\n\tif (glassed_island_level(level))",
                              "\tif (glassed_island_level(level))"), "pick", "the menus' map is"),
    # the island kept for the lobby after the match: with no gametype there, co-op's level
    "lobby-after-on-island": ((ISLAND, "\tgame_engine_override_map_name(glassed_island_earlier());\n",
                               "\tgame_engine_override_map_name(GLASSED_ISLAND_LEVEL);\n"), "lobby-after",
                              "the lobby after the match on"),
    # ... the map picked while it is Glassed not the one after it
    "picked-map-not-after": ((ISLAND, "\tglassed_island_earlier_keep(level);\n\tglassed_island_lobby_after_set();\n",
                              "\tglassed_island_earlier_keep(level);\n"), "lobby-after",
                             "the map picked is not the lobby's after it"),
    # ... nor the host's own, the lobby on the level already as Glassed was picked
    "already-there": ((ISLAND, "\tif (glassed_island_variant(variant, options))\n\t\tglassed_island_lobby_after_set();\n",
                       ""), "lobby-after", "Glassed picked on the level"),
    # ... nor after a host_map's
    "after-command-on-island": ((ISLAND, "\t\tglassed_island.put = TRUE;\n\t}\n\tglassed_island_lobby_after_set();\n",
                                 "\t\tglassed_island.put = TRUE;\n\t}\n"), "lobby-after", "host_map's Glassed, and after it"),
    # ... nor in a game hosted after a match left
    "hosted-again-on-island": ((ISLAND, "if (glassed_island.put && glassed_island_level(level))", "if (FALSE)"),
                               "lobby-after", "a new lobby after a match left"),
    # co-op's level taken from a new server
    "coop-server-moved": ((ISLAND, "if (glassed_island.put && glassed_island_level(level))",
                           "if (glassed_island_level(level))"), "lobby-after", "co-op's level not kept"),
    # an MCC map picked, and the one shown while it is checked kept in its place
    "mcc-map-lost": ((ISLAND, "!mcc_ui_network_map_pending(server)))", "TRUE))"), "mcc-map",
                     "the lobby after it is set up on"),
    # ... the map changed while it is checked
    "changed-while-checked": ((ISLAND, "\tif (mcc_ui_network_map_pending(server))\n\t\treturn;\n", ""), "mcc-map",
                              "the map changed while it was checked"),
    # ... its chooser not asking
    "mcc-takes-it": ((WIDGET, "if (!glassed_island_map_chosen(level_name))", "if (TRUE)"), "mcc-map", "took Glassed to"),
    # a lobby moved with Glassed and Duel off
    "moved-with-both-off": ((ISLAND, "(enabled && !royale)", "!royale"), "both-off", "with both off"),
    # Duel on the island, which halts the game
    "duel-on-the-island": ((ISLAND, "royale_glassed_enabled() || duel_enabled()", "royale_glassed_enabled()"), "both-off",
                           "left on the island"),
    # Host Controls' lists: every map for Glassed
    "every-map-listed": ((HOST, "!host_game.gametypes[gametype].glassed", "TRUE"), "lists", "Glassed's maps"),
    # ... for a saved one
    "saved-not-asked": ((HOST, "gametype->glassed = host_game_gametype_glassed(gametype->name);",
                         "gametype->glassed = FALSE;"), "lists", "a saved Glassed's maps"),
    # ... Glassed listed while it is off
    "listed-off": ((HOST, "if (royale_glassed_enabled() && host_game.gametype_count", "if (host_game.gametype_count"),
                   "lists", "off, 5 gametypes"),
    # ... Duel left out of them
    "duel-left-out": ((HOST, "if (duel_enabled() && host_game.gametype_count", "if (FALSE && host_game.gametype_count"),
                      "lists", "Duel on, 5 gametypes"),
    # ... Duel listed while it is off
    "duel-listed-off": ((HOST, "if (duel_enabled() && host_game.gametype_count", "if (host_game.gametype_count"),
                        "lists", "6 gametypes, the third"),
    # ... Duel taking the maps of the gametype whose place it has
    "duel-in-glassed-place": ((HOST, "\t\tgametype->glassed = FALSE;\n", ""), "lists", "Duel in Glassed's place"),
    # the playlist not read again as game.glassed changes
    "playlist-not-read-again": ((HOST, " &&\n\t\thost_game.playlist_glassed == royale_glassed_enabled())", ")"), "playlist",
                                "Glassed on and refused"),
    # another gametype left on the island
    "left-on-the-island": ((ISLAND, "if (on_island && (put || (enabled && !royale)))", "if (FALSE)"), "map-back", "after Glassed on"),
    # ... Royale alone
    "royale-left-there": ((ISLAND, "if (on_island && (put || (enabled && !royale)))", "if (on_island && !royale)"), "map-back",
                          "after Glassed on"),
    # the host's map not kept
    "earlier-lost": ((ISLAND, "\t\tglassed_island_earlier_keep(level);\n\t\tglassed_island.put = TRUE;\n",
                      "\t\tglassed_island.put = TRUE;\n"), "map-back", "the lobby after it is set up on"),
    # ... by a host_map either
    "earlier-lost-by-command": ((HOST, "\tglassed_island_map_left(entry->level);\n", ""), "host-map", "CTF after it on"),
    # a co-op level kept as a multiplayer gametype's map
    "coop-level-kept": ((ISLAND, " || custom_edition_maps_level_campaign(level))", ")"), "map-back", "Slayer on"),
    # a map picked takes Glassed with it
    "map-takes-it": ((CHOOSERS, "if (!glassed_island_map_chosen(map_name))", "if (TRUE)"), "map-while-glassed",
                     "took Glassed to"),
    # the map picked while it is Glassed forgotten
    "picked-map-lost": ((ISLAND, "\tglassed_island_earlier_keep(level);\n\tglassed_island_lobby_after_set();\n",
                         "\tglassed_island_lobby_after_set();\n"), "map-while-glassed", "the lobby after it is set up on"),
    # co-op's own level taken from it
    "coop-moved": ((ISLAND, "\tif (!engine)\n\t\treturn _glassed_island_map_kept;\n", ""), "others-untouched",
                   "co-op taken off"),
    # no island here, and set all the same
    "missing-unsaid": ((ISLAND, "if (!glassed_island_present())", "if (FALSE)"), "no-island", "without its map"),
    # the gametype set whatever is said
    "gametype-set-anyway": ((CHOOSERS, "\tif (!glassed_island_gametype_chosen(&profile, &options))\n\t\treturn FALSE;\n",
                             "\tglassed_island_gametype_chosen(&profile, &options);\n"), "no-island", "without its map"),
    # Server Setup's edited gametype not asked about
    "setup-unasked": ((CHOOSERS, "\tif (!glassed_island_gametype_chosen(variant, options))\n\t\treturn FALSE;\n", ""),
                      "setup", "Team Slayer on"),
    # a setting changed under the lobby
    "never-put-right": ((ISLAND, "if (glassed_island_settle(&variant, &options))", "if (TRUE)"), "setting-changed",
                        "a Legacy game on"),
    # a started game's map changed
    "changed-in-play": ((ISLAND, "\n\t\tnetwork_game_server_playing(server) || network_game_server_port_start_sent(server))",
                         "\n\t\tFALSE)"), "setting-changed", "the map changed in a game"),
    # debug.network_test's own games put right too
    "test-put-right": ((ISLAND, "|| !glassed_island.picked ||", "||"), "test-setting", "the test's map"),
    # the island for any gametype
    "island-for-all": ((ISLAND, "return on_island ? _glassed_island_entry_campaign : _glassed_island_entry_plays;",
                        "return _glassed_island_entry_plays;"), "rotation", "b30 not refused"),
    # Glassed on any map
    "glassed-anywhere": ((ISLAND, "return on_island ? _glassed_island_entry_plays : _glassed_island_entry_elsewhere;",
                          "return _glassed_island_entry_plays;"), "rotation", "bloodgulch:glassed not refused"),
    # every campaign level taken for the island
    "any-level": ((ROTATION, ' && !strcmp(entry->map_name, "b30"))', ")"), "rotation", "a30:glassed not refused"),
    # a Custom Edition map of its name
    "custom-island": ((ROTATION, "!coop && entry->map_kind != _server_map_custom &&", "!coop &&"), "rotation",
                      "b30:glassed not refused"),
    # the name's path left a multiplayer map's
    "path-wrong": ((ROTATION, '\t\tsnprintf(entry->level, sizeof(entry->level), "levels\\\\b30\\\\b30");\n', ""),
                   "rotation", "the island's level is"),
    # the gametype not asked
    "unchecked": ((GAMETYPES, "\tglassed_island_check_entry(entry, &variant, &options);\n", ""), "rotation",
                  "bloodgulch:glassed not refused"),
    # Glassed off played as Slayer
    "off-plays": ((ISLAND, "\tif (!enabled)\n\t\treturn _glassed_island_entry_off;\n", ""), "rotation",
                  "b30:glassed not refused"),
    # ... a server's owner not told that it has to start again, or a player told to
    "off-no-restart": ((ISLAND, "\"%s\", halo_server_mode() ?\n\t\t\t\"Glassed is off", "\"%s\", FALSE ?\n\t\t\t\"Glassed is off"),
                       "rotation", "b30:glassed not refused"),
    "off-restart-all": ((ISLAND, "\"%s\", halo_server_mode() ?\n\t\t\t\"Glassed is off", "\"%s\", TRUE ?\n\t\t\t\"Glassed is off"),
                        "rotation", "a player told to restart a server"),
    # ... and on a Legacy server
    "legacy-plays": ((ISLAND, "\tif (legacy)\n\t\treturn _glassed_island_entry_legacy;\n", ""), "rotation",
                     "b30:glassed not refused"),
    # Duel off played as Slayer
    "duel-off-plays": ((ISLAND, "\t\tif (!duel_enabled())\n", "\t\tif (FALSE)\n"), "rotation",
                       "chillout:duel not refused"),
    # ... and on a Legacy server
    "duel-legacy-plays": ((ISLAND, "\t\telse if (legacy)\n", "\t\telse if (FALSE)\n"), "rotation",
                          "chillout:duel not refused"),
    # ... every gametype refused with it
    "duel-off-refuses-all": ((ISLAND, " &&\n\t\toptions->mode == _game_mode_duel)", ")"), "rotation", "refused: Duel is"),
    # ... Duel on teams with it, which is Team Slayer whatever game.duel says
    "duel-off-refuses-teams": ((ISLAND, " && !variant->universal_variant.teams &&\n\t\toptions->mode == _game_mode_duel",
                                " &&\n\t\toptions->mode == _game_mode_duel"), "rotation", "chillout:duel_teams"),
    # ... said over the island's own reason
    "duel-off-over-island": ((ISLAND, "if (!entry->rejected[0] && variant->game_engine_index", "if (variant->game_engine_index"),
                             "rotation", "b30:duel not refused"),
    # the playlist not read again as game.duel changes
    "playlist-duel-not-read-again": ((HOST, " && host_game.playlist_duel == duel_enabled() &&", " &&"), "playlist",
                                     "Duel on and refused"),
    # host_map's Glassed on a lobby the PC menus did not set up: the map rule off
    "host-map-unpicked": ((ISLAND, "too) */\n\tglassed_island.picked = TRUE;\n", "too) */\n"), "host-map-first",
                          "a map picked after host_map's Glassed took it"),
    # a map alone: the gametype kept not asked for
    "kept-unasked": ((HOST, "if (keeps && glassed_island_hosting())", "if (FALSE)"), "host-map", "Glassed kept elsewhere"),
    # Host Controls' Restart round, and its CURRENT map now, in a Glassed match: a lobby with no gametype
    "restart-without": ((HOST, "\tif (!applied && restarting)\n\t\tapplied = host_game_apply_island_again();\n", ""),
                        "played-again", "the round started over"),
    # ... and offline, which has no changes of game
    "restart-offline": ((HOST, "return restarting && !halo_server_mode() && host_game_apply_island_again();",
                         "return FALSE;"), "played-again", "the offline round"),
    "current-without": ((HOST, "if (!(checked.island && !entry->gametype[0] && !glassed_island_hosting() &&\n"
                         "\t\tglassed_island_played(&variant, &options)) &&\n\t\t!", "if (!"), "played-again",
                        "the round started over"),
    "played-elsewhere": ((ISLAND, "\tglassed_island.played = FALSE;\n", ""), "played-again", "another server's match"),
    # a Legacy host's game ended for a Glassed its lobby then refuses
    "legacy-game-ended": ((HOST, "if (entry.island && !network_host_game_in_lobby() && !network_standard_hosting())",
                           "if (FALSE)"), "host-map-legacy", "a Legacy game ended for Glassed"),
    # a Legacy host's lobby set to the island, for Slayer
    "legacy-host": ((HOST, "if (!checked.rejected[0] && checked.island && !glassed_island_variant(&variant, &options))",
                     "if (FALSE)"), "host-map-legacy", "a Legacy game on the island"),
    # ... for a Duel, in its game and in its lobby
    "legacy-duel-game-ended": ((HOST, "if (!network_host_game_in_lobby() && !network_standard_hosting() && host_game_entry_duel",
                                "if (FALSE && host_game_entry_duel"), "host-map-legacy", "a Legacy game ended for Duel"),
    "legacy-duel-host": ((HOST, "if (!checked.rejected[0] && !network_standard_hosting() && host_game_entry_duel",
                          "if (FALSE && host_game_entry_duel"), "host-map-legacy", "Duel in a Legacy lobby"),
    # the lobby's words of Slayer
    "kills-said": ((LOBBY, "\tcase _game_mode_glassed:\n", "\tcase NUMBER_OF_GAME_MODES:\n"), "lobby-words",
                   "Glassed's limits"),
    "time-said": ((LOBBY, "\t\tminutes = 0;\n", ""), "lobby-words", "Glassed's limits"),
    "rounds-bare": ((LOBBY, 'L"First to %ld rounds"', 'L"%ld rounds"'), "lobby-words", "Duel's limits"),
}


def source(relative):
    return read(relative).replace("\r\n", "\n")


def generated(fault=None):
    engine, header = source("source/game/game_engine.h"), source("port/linux/src/server_rotation.h")
    island, host, host_header = source(ISLAND), source(HOST), source("port/linux/game/network_host_game.h")
    types = "\n\n".join([
        enum_with(engine, "game_engine_ctf"), enum_with(engine, "_game_mode_glassed"),
        enum_with(header, "SERVER_ENTRY_TEXT_SIZE"), enum_with(header, "_server_map_custom"),
        structure(header, "server_rule"), structure(header, "server_entry"), structure(header, "server_rotation"),
        enum_with(source("port/linux/game/server_gametypes.h"), "SERVER_GAMETYPE_SHOWN_SIZE ="),
        enum_with(host_header, "_host_game_after"), enum_with(host_header, "HOST_GAME_MAP_SIZE ="),
        enum_with(host_header, "_host_game_take_change"), structure(host_header, "host_game_map"),
        structure(host_header, "host_game_gametype"), enum_with(host, "HOST_GAME_LISTS_INTERVAL ="),
        source("port/linux/game/glassed_island.h")]) + "\n"
    code = {
        ENGINE: "\n\n".join(function(source(ENGINE), name) for name in (
            "game_engine_get_current_stage", "game_engine_playlist_next", "game_engine_override_map_name")),
        # (the whole module after its includes and the one declaration under them)
        ISLAND: island[island.index("#define GLASSED_ISLAND_LEVEL_SIZE"):],
        SERVER: "\n\n".join(function(source(SERVER), name) for name in (
            "network_game_server_variant_options", "network_game_server_setup_game_from_playlist")),
        ROTATION: function(source(ROTATION), "server_rotation_check_kind"),
        GAMETYPES: function(source(GAMETYPES), "server_gametype_check_entry"),
        CHOOSERS: "\n\n".join(function(source(CHOOSERS), name) for name in (
            "ui_widget_port_multiplayer_map_choose", "ui_widget_port_gametype_choose", "ui_widget_port_game_variant_set")),
        WIDGET: function(source(WIDGET), "ui_widget_port_mcc_multiplayer_map_choose"),
        HOST: re.search(r"^static struct\n\{.*?^\} host_game = .*?;$", host, re.M | re.S).group(0) + "\n\n" +
        "\n\n".join(function(host, name) for name in (
            "network_host_game_playlist_after", "network_host_game_playlist_try", "network_host_game_lobby_takes",
            "network_host_game_entry_keeps", "network_host_game_variant_kept", "host_game_hosting_any",
            "network_host_game_cooperative", "network_host_game_hosting", "network_host_game_in_lobby", "host_game_entry",
            "host_game_entry_duel",
            "host_game_apply_limits", "host_game_apply", "host_game_apply_entry", "host_game_apply_limits_to_lobby",
            "network_host_game_playlist", "network_host_game_cancel", "network_host_game_change",
            "host_game_apply_island_again", "network_host_game_lobby_take", "host_game_gametype_glassed", "host_game_map_listed", "host_game_lists_read",
            "network_host_game_maps", "network_host_game_gametypes", "network_host_game_gametype_maps")),
        LOBBY: "\n\n".join(function(source(LOBBY), name) for name in (
            "lobby_board_limits_text", "lobby_gametype_description")),
    }
    if fault:
        where, before, after = NEGATIVE_CONTROLS[fault][0]
        code[where] = mutated(code[where], before, after)
    return (("under_test_types.inc", types), ("under_test.inc", "\n\n".join(code.values()) + "\n"))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("glassed_island", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control", NEGATIVE_CONTROLS)
def test_negative_control(control):
    """each fault fails its case at the check its control names"""
    _, case, message = NEGATIVE_CONTROLS[control]
    status, output = run(build("glassed_island", generated(control)), case)
    assert status == CHECK_FAILED, f"glassed_island with a fault ({control}) passed '{case}': the test cannot see it"
    assert message in output, f"glassed_island with a fault ({control}) failed '{case}' elsewhere, not '{message}': {output}"


# calls of what only the whole game runs: the file, the function, and the texts that must be there, in order, ours
# the one whose absence the test must see
WIRING = {
    # told of a new server before its lobby is set up
    "server-created": (SERVER, "network_game_server_create", "glassed_island_server_created();", (
        "glassed_island_server_created();", "network_game_server_reset_to_pregame(server)")),
    # Host Controls' score and time limits, which do not end Glassed
    "limits-hidden": (CONTROLS, "host_game_rows_read", "!glassed_island_hosting()", (
        "case _host_game_score_limit:", "case _host_game_time_limit:", "!glassed_island_hosting()",
        "case _host_game_lock_teams:")),
    # the lobby's MAP, whose arrows and list would change only the map kept for the next gametype
    "lobby-map-kept": (LOBBY, "pc_menu_lobby_action", 'if (!strncmp(name, "lobby map ", 10) && glassed_island_hosting())', (
        'if (!strncmp(name, "lobby map ", 10) && glassed_island_hosting())', "return FALSE;",
        'if (!strcmp(name, "lobby map pick"))', "host_lobby_open_map_picker(", 'if (!strncmp(name, "lobby map ", 10))',
        "ui_widget_port_multiplayer_map_choose(next)")),
    # ... and dimmed
    "lobby-map-dimmed": (LOBBY, "pc_menu_lobby_value", "yes = glassed_island_hosting();", (
        '!strcmp(name, "lobby.map.kept")', "yes = glassed_island_hosting();")),
    # ... and its MAPS, the chosen gametype's
    "maps-by-gametype": (CONTROLS, "host_entries_read", "network_host_game_gametype_maps(host_menu.gametype,", (
        "network_host_game_gametype_maps(host_menu.gametype, &host_menu.maps)",)),
    # a dedicated server's entry checked again where its game is set up, after its gametype is built and before
    # the lobby's map is set: server.game_mode may have turned Legacy since the rotation was read
    "server-checks-again": (DIRECTOR, "server_apply_entry", "glassed_island_check_entry(&checked, &variant, &options);", (
        "server_gametype_build(entry->gametype", "checked = *entry;", "checked.rejected[0] = 0;",
        "glassed_island_check_entry(&checked, &variant, &options);", "if (checked.rejected[0])",
        "snprintf(server.rotation.entries[index].rejected", '"%s", checked.rejected);', "return FALSE;",
        "main_set_multiplayer_map_name(entry->level);")),
    # ... its reason kept on the rotation's entry, not "could not be set up" over it
    "server-reason-kept": (DIRECTOR, "server_lobby", "else if (!server.rotation.entries[index].rejected[0])", (
        "if (!server_apply_entry(entry, index))", "server.has_interposed = FALSE;",
        "else if (!server.rotation.entries[index].rejected[0])", '"could not be set up");')),
    # ... and the lobby's entry set up, and so checked, again when the kind of game hosted changes
    "server-mode-sets-again": (DIRECTOR, "server_game_mode_update", "server.entry_applied = FALSE;", (
        "if (strcmp(before, after))", "if (server.state == _server_state_lobby && server.entry_applied",
        "server.index = (server.current_index + server.rotation.count - 1) %", "server.entry_applied = FALSE;")),
    # ... the rotation stepped back in the lobby only, as sv_map's now: a change caught as a game ends, before the
    # lobby, would otherwise play that game again
    "server-mode-lobby-only": (DIRECTOR, "server_game_mode_update", "server.state == _server_state_lobby && ", (
        "if (strcmp(before, after))", "if (server.state == _server_state_lobby && server.entry_applied",
        "server.index = (server.current_index + server.rotation.count - 1) %")),
}


def wired(code, texts):
    """whether the texts are in the code (its comments left out), one after the other"""
    code, at = re.sub(r"/\*.*?\*/", "", code, flags=re.S), 0
    for text in texts:
        at = code.find(text, at)
        if at < 0:
            return False
        at += len(text)
    return True


@pytest.mark.parametrize("name", WIRING)
def test_wiring(name):
    where, caller, ours, texts = WIRING[name]
    code = function(source(where), caller)
    assert wired(code, texts), f"{caller} of {where} no longer has {texts}"
    assert not wired(mutated(code, ours, ""), texts), f"the test cannot see {ours} gone from {caller}"


def map_choice_faults(text):
    """the lobby's MAP choice has the binding that dims it"""
    choice = re.search(r'<choice label="MAP"[^>]*>', text)
    return not choice or 'dim="lobby.map.kept"' not in choice.group(0)


def test_lobby_map_choice_dims():
    text = source("port/assets/menus/screens/lobby.xml")
    assert not map_choice_faults(text)
    assert map_choice_faults(mutated(text, ' dim="lobby.map.kept"', ""))
