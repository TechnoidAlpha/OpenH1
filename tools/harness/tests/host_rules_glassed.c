/*
HOST_RULES_GLASSED.C (test)

Host Controls' VEHICLES and the console's host_vehicles
(port/linux/game/network_host_rules.c) in a Glassed game: no row, and no
change by any way, in the lobby or in play (game_engine_vehicle_set_changed
would delete Glassed's own vehicles); every other gametype's as it was.
test_host_rules_glassed.py takes the code (config.inc, under_test.inc).
*/

#include "harness.h"

#define NUMBEROF(array) ((long)(sizeof(array) / sizeof((array)[0])))

#include "config.inc"

struct universal_variant { boolean teams; unsigned long flags; long weapon_set, vehicle_set; };
struct game_variant { long game_engine_index; struct universal_variant universal_variant; };
struct game_variant_options
{
	byte vehicle_set[2];
	byte vehicle_counts[2][NUMBER_OF_VARIANT_VEHICLES];
	byte loadout, primary_weapon, secondary_weapon, mode;
};
struct network_game { struct game_variant variant; struct game_variant_options variant_options; };
struct network_game_server { struct network_game game; };

/* ---------- the host's server, in its lobby or in play */

static struct network_game_server test_server;
static boolean in_lobby;
static struct game_variant game_variant;
static struct game_variant_options game_options;
static long vehicle_changes, lobby_changes;
static char said[512];

static struct { unsigned long waiting_mask, waiting_flags; } host_rules;

static struct network_game_server *global_network_game_server_get(void) { return &test_server; }
static struct network_game *network_game_server_get_game(struct network_game_server *server) { return &server->game; }
#define network_host_controls_available() TRUE
#define network_host_game_hosting() TRUE
#define network_host_game_in_lobby() (in_lobby)
#define game_engine_running() (!in_lobby)
#define game_engine_get_variant() (&game_variant)
#define game_variant_options_get() (&game_options)
#define game_set_game_variant_options(options) (game_options = *(options))
#define network_game_server_playing(server) (!in_lobby)
#define network_game_server_port_start_sent(server) FALSE
#define network_standard_hosting() TRUE
#define host_rules_opence_machines() 0
#define host_rules_log_vehicles() ((void)0)
#define host_rules_send(flags) ((void)0)
#define _error_log 0
#define error(...) ((void)0)
#define player_ui_set_game_variant(variant) (test_server.game.variant = *(variant))
#define player_ui_set_game_variant_options(options) (test_server.game.variant_options = *(options))
#define network_game_server_change_game_variant(server, variant) (lobby_changes++)
#define console_warning(...) snprintf(said, sizeof(said), __VA_ARGS__)
#define console_printf(clear, ...) snprintf(said, sizeof(said), __VA_ARGS__)

static void game_engine_vehicle_set_changed(short *removed, short *placed, short *waiting)
{
	*removed = *placed = *waiting = 0;
	vehicle_changes++;
}

/* (glassed_island.c's: free for all Slayer of Glassed's mode) */
static boolean glassed_island_variant(struct game_variant const *variant, struct game_variant_options const *options)
{
	return variant->game_engine_index == game_engine_slayer && !variant->universal_variant.teams &&
		options->mode == _game_mode_glassed;
}

#include "under_test.inc"

/* ---------- the cases */

/* a gametype of a mode, its vehicles none, in the lobby or in play */
static void host(boolean lobby, short mode, boolean teams)
{
	memset(&test_server, 0, sizeof(test_server));
	in_lobby = lobby;
	test_server.game.variant.game_engine_index = game_engine_slayer;
	test_server.game.variant.universal_variant.teams = teams;
	test_server.game.variant.universal_variant.vehicle_set = 1;
	test_server.game.variant_options.vehicle_set[0] = test_server.game.variant_options.vehicle_set[1] = 1;
	test_server.game.variant_options.mode = (byte)mode;
	game_variant = test_server.game.variant;
	game_options = test_server.game.variant_options;
	vehicle_changes = lobby_changes = 0;
	said[0] = 0;
}

static boolean has_row(short wanted)
{
	short rows[NUMBER_OF_HOST_RULES];
	short count = network_host_rules_rows(rows, NUMBER_OF_HOST_RULES), index;

	for (index = 0; index < count; index++)
	{
		if (rows[index] == wanted)
			return TRUE;
	}
	return FALSE;
}

/* the vehicle sets of the game, or of the lobby's record */
static short set_of(short side)
{
	return in_lobby ? test_server.game.variant_options.vehicle_set[side] : game_options.vehicle_set[side];
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";
	boolean result;
	short lobby;

	CASE("glassed-rows")
	{
		for (lobby = FALSE; lobby <= TRUE; lobby++)
		{
			host(lobby, _game_mode_glassed, FALSE);
			CHECK(!has_row(_host_rule_vehicles) && !has_row(_host_rule_vehicles_blue), "Glassed's VEHICLES row (lobby %d)",
				lobby);
			CHECK(has_row(_host_rule_weapons) && has_row(_host_rule_shields) && has_row(_host_rule_save),
				"Glassed's other rows gone (lobby %d)", lobby);
		}
		return 0;
	}
	CASE("glassed-step")
	{
		for (lobby = FALSE; lobby <= TRUE; lobby++)
		{
			host(lobby, _game_mode_glassed, FALSE);
			CHECK(!network_host_rules_step(_host_rule_vehicles, 1) && !network_host_rules_step(_host_rule_vehicles, -1),
				"Glassed's vehicles changed (lobby %d)", lobby);
			CHECK(!vehicle_changes && !lobby_changes && set_of(0) == 1 && set_of(1) == 1,
				"%ld changes in play, %ld in the lobby, the set %d", vehicle_changes, lobby_changes, set_of(0));
			CHECK(network_host_rules_step(_host_rule_weapons, 1), "Glassed's weapons not changed (lobby %d)", lobby);
		}
		return 0;
	}
	CASE("glassed-console")
	{
		for (lobby = FALSE; lobby <= TRUE; lobby++)
		{
			host(lobby, _game_mode_glassed, FALSE);
			result = TRUE;
			CHECK(network_host_rules_console("host_vehicles warthog", &result) && !result, "host_vehicles taken (lobby %d)",
				lobby);
			CHECK(strstr(said, "not in Glassed"), "said: %s", said);
			CHECK(!vehicle_changes && !lobby_changes && set_of(0) == 1, "the vehicles changed (lobby %d)", lobby);
		}
		return 0;
	}
	CASE("others")
	{
		static struct { short mode; boolean teams; } const games[] =
		{
			{ _game_mode_none, FALSE }, { _game_mode_none, TRUE }, { _game_mode_royale, FALSE }, { _game_mode_duel, FALSE },
			/* (Glassed's mode on teams is Slayer) */
			{ _game_mode_glassed, TRUE }
		};
		short index;

		for (lobby = FALSE; lobby <= TRUE; lobby++)
		{
			for (index = 0; index < NUMBEROF(games); index++)
			{
				host(lobby, games[index].mode, games[index].teams);
				CHECK(has_row(_host_rule_vehicles) && has_row(_host_rule_vehicles_blue) == games[index].teams,
					"game %d's VEHICLES rows (lobby %d)", index, lobby);
				CHECK(network_host_rules_step(_host_rule_vehicles, 1) && set_of(0) == 2, "game %d's step gave %d", index,
					set_of(0));
				CHECK(lobby ? lobby_changes == 1 : vehicle_changes == 1, "game %d's vehicles not changed (lobby %d)", index,
					lobby);
				CHECK(network_host_rules_console("host_vehicles none", &result) && result && set_of(0) == 1,
					"game %d's host_vehicles: %s", index, said);
			}
			CHECK(network_host_rules_console("host_vehicles nonsense", &result) && !result && strstr(said, "give default"),
				"a wrong set: %s", said);
		}
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
