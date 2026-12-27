"""The bots of a game in progress as people come and go (source/networking/network_server_manager.c): a Royale or
Glassed round keeps the bots it began with, since one who joins in play only watches; a full game gives up a bot that
is out before one in the fight, and a person's squadmate last (port/linux/game/royale.c), and one the bots
fill starts with places over its people's most, so it is not full, and the host's MAX PLAYERS is taken whatever it
is, the clients' number left alone once the round has started; a Duel fighter stays to the
end of the round (port/linux/game/duel.c); every other game's bots leave and come back as before."""

import re
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[2]))
from harness import CHECK_FAILED, build, constant, enum_with, function, mutated, read, run, structure  # noqa: E402

CASES = ["joiner-in-play", "leaver-in-play", "lobby-phase", "no-people", "full-out-first", "full-order", "duel-line",
         "slayer", "room-kept", "numbers-agree", "people-capped", "other-room", "top", "max-raised", "max-new-game", "max-again", "max-past", "max-slayer"]

SERVER = "source/networking/network_server_manager.c"
ROYALE = "port/linux/game/royale.c"
DUEL = "port/linux/game/duel.c"
FUNCTIONS = [
    (ROYALE, "royale_slot"), (ROYALE, "royale_bots_settled"), (ROYALE, "royale_leave_rank_rule"),
    (ROYALE, "royale_bot_leave_rank"), (DUEL, "duel_player_in_round"),
    (SERVER, "network_game_server_port_bot_player"), (SERVER, "network_game_server_port_bots_census"),
    (SERVER, "network_game_server_lobby_is_open"), (SERVER, "network_game_server_port_bots_human_maximum"),
    (SERVER, "network_game_server_port_bots_round_kept"), (SERVER, "network_game_server_port_bots_start_room"),
    (SERVER, "network_game_server_port_bots_room"),
    (SERVER, "network_game_server_port_bots_wanted"), (SERVER, "network_game_server_port_bots_team"),
    (SERVER, "network_game_server_port_bots_leaver"), (SERVER, "network_game_server_port_bots_leave"),
    (SERVER, "network_game_server_port_bots_ingame"), (SERVER, "network_game_server_port_bots_make_room"),
    (SERVER, "network_game_server_has_room_for_player"),
    (SERVER, "network_game_server_port_settings_apply"), (SERVER, "network_game_server_port_set_settings"),
]

# a fault, the function it is in, and the cases that must catch it
NEGATIVE_CONTROLS = {
    # (as it was: a living bot out of the round for one who watches)
    "no-hold": (("royale_bots_settled(NETWORK_GAME_PLAYER_QUIT_DELAY)", "FALSE"),
                "network_game_server_port_bots_ingame", ["joiner-in-play", "leaver-in-play"]),
    # (a server nobody plays on kept full of bots)
    "hold-with-nobody": (("census.humans > 0 && royale_bots_settled(", "royale_bots_settled("),
                         "network_game_server_port_bots_ingame", ["no-people"]),
    "hold-for-all": (("royale_active() && ", ""), "royale_bots_settled", ["slayer"]),
    # (one who joins in the round's lobby plays: a bot makes room)
    "hold-the-lobby": (("royale.rules.phase != ROYALE_RULES_PHASE_LOBBY", "TRUE"), "royale_bots_settled",
                       ["lobby-phase"]),
    # (a bot told to go at the lobby's end drawn into a squad, then gone)
    "late-lobby-leave": (("royale.settings.lobby_ticks - royale.rules.phase_time <= quit_ticks + 10", "FALSE"),
                         "royale_bots_settled", ["lobby-phase"]),
    # (the lowest score: one in the fight before one out)
    "score-only": (("rank = royale_bot_leave_rank(player_index) + (duel_player_in_round(player_index) ? 1 : 0);",
                    "rank = 0;"), "network_game_server_port_bots_leaver", ["full-out-first", "duel-line"]),
    "person-forgotten": (("return mate_person ? rank + 3 : rank;", "return rank;"), "royale_leave_rank_rule",
                         ["full-order"]),
    "fighter-taken": (("duel_player_in_round(network_game_server_port_bot_player(&server->game.players[slot]))",
                       "FALSE"), "network_game_server_port_bots_ingame", ["duel-line"]),
    # (as it was: a game of 16 filled to 16 is full, and each joiner costs a bot)
    "no-room": (("room = MIN(PIN(bots_wanted_count(), 0, BOTS_MAXIMUM), MIN(bots_fill_to(), human_maximum));",
                 "room = 0;"), "network_game_server_port_bots_start_room", ["room-kept", "numbers-agree"]),
    # (the host's number changed while the clients' stay)
    "written-in-play": (("network_game_server_port_bots_round_kept(server) && !network_game_server_lobby_is_open(server)",
                         "FALSE"), "network_game_server_port_bots_room", ["numbers-agree"]),
    "room-for-all": (("(mode == _game_mode_royale || mode == _game_mode_glassed)", "(TRUE || mode)"),
                     "network_game_server_port_bots_round_kept", ["other-room"]),
    # (the host's pick of the number the bots had raised it to, taken for no pick)
    "pick-unseen": (("network_game_server_bots.written_maximum = NONE;", ""),
                    "network_game_server_port_settings_apply", ["max-raised", "max-new-game"]),
    # (the clients' number written over in a round that has started)
    "number-wiped": (("network_game_server_port_bots_round_kept(server) && maximum_players > 0", "FALSE"),
                     "network_game_server_port_set_settings", ["max-again", "max-past"]),
}


def generated(fault=None, faulty_function=None):
    server = read(SERVER)
    limits = read("port/linux/include/halo_port_limits.h")
    config = "".join(f"#define {name} {constant(limits, name)}\n" for name in
                     ("HALO_PORT_MAXIMUM_NETWORK_MACHINES", "HALO_PORT_MAXIMUM_NETWORK_PLAYERS",
                      "HALO_PORT_MAXIMUM_NETWORK_MESSAGE_SIZE"))
    config += f"#define MILLISECONDS_PER_SECOND {constant(read('source/cseries/cseries.h'), 'MILLISECONDS_PER_SECOND')}\n"
    config += f"#define MAXIMUM_LOCAL_PLAYERS {constant(read('source/game/players.h'), 'MAXIMUM_LOCAL_PLAYERS')}\n"
    config += "".join(re.findall(r"^#define BOTS_(?:MAXIMUM|FIRST_MACHINE) .*\n", read("port/linux/game/bots.h"), re.M))
    config += enum_with(server, "MAXIMUM_NETWORK_MACHINE_COUNT =") + "\n"
    config += enum_with(server, "_network_game_server_state_pregame") + "\n"
    config += enum_with(read("source/networking/network_messages.h"), "_message_server_remove_player_ingame") + "\n"
    config += enum_with(read("source/game/game_engine.h"), "_game_mode_glassed") + "\n"
    # (the time to a bot's return, the census and what the server remembers of its bots)
    records = structure(server, "message_server_remove_player_ingame") + "\n" + \
        server[server.index("enum\n{\n\t/* (a game in progress: the time from a bot's"):
               server.index("static void network_game_server_port_bots_census(")] + "\n"
    rules = re.sub(r'^#include .*$', "", read("port/linux/game/royale_rules.h") + "\n" +
                   read("port/linux/game/royale_rules.c") + "\n" + read("port/linux/game/duel_rules.h"), flags=re.M)
    rules += "\n" + function(read("port/linux/game/duel_rules.c"), "duel_rules_fighter_side") + "\n"
    code = ""
    for path, name in FUNCTIONS:
        text = function(read(path), name)
        if fault and name == faulty_function:
            text = mutated(text, *fault)
        code += (text if text.startswith("static ") else "static " + text) + "\n"
    return (("config.inc", config), ("records.inc", records), ("rules.inc", rules), ("under_test.inc", code))


@pytest.mark.parametrize("case", CASES)
def test_case(case):
    status, output = run(build("server_bots_round", generated()), case)
    assert status == 0, output


@pytest.mark.parametrize("control, case", [(control, case) for control, (_, _, cases) in NEGATIVE_CONTROLS.items()
                                           for case in cases])
def test_negative_control(control, case):
    fault, name, _ = NEGATIVE_CONTROLS[control]
    status, output = run(build("server_bots_round", generated(fault, name)), case)
    assert status == CHECK_FAILED, \
        f"server_bots_round with a fault ({control}) passed '{case}': the test cannot see it"


START = "\t\tnetwork_game_server_port_bots_start_room(server);\n\t\tif (network_game_server_send_game_settings_to_all_machines("


def room_before_the_settings(text):
    """the start sets the room once, just before the settings every machine starts with"""
    return text.count(START) == 1


def test_the_start_sets_the_room():
    text = function(read(SERVER), "network_game_server_start_network_game")
    assert room_before_the_settings(text)
    assert not room_before_the_settings(mutated(text, "\t\tnetwork_game_server_port_bots_start_room(server);\n", ""))
