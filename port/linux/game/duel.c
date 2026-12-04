/*
DUEL.C

Duel, GOAT H1's round-based fight on the normal multiplayer maps (duel.h),
a mode of free for all Slayer (game_modes.c): one life a round, winner
stays on, the rest wait in a line. Hidden behind game.duel.
*/

#include "cseries.h"
#include "game/game.h"
#include "networking/network_game_globals.h"
#include "duel.h"
#include "network_standard.h"

/* port/linux/src/port_config.c */
int config_boolean(char const *name);

boolean duel_enabled(
	void)
{
	return config_boolean("game.duel") != 0;
}

boolean duel_allowed(
	void)
{
	/* (as Royale's, by game.duel: a Standard game's host or client, or a
	game of this machine alone) */
	return network_standard_simulation_fixes() &&
		(duel_enabled() || network_game_distributed_client() ||
			game_connection() == _game_connection_film_playback);
}
