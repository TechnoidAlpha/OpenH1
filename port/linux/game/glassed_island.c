/*
GLASSED_ISLAND.C

Glassed is played on one map, The Silent Cartographer (b30): the island its
fire, loot, gulag and Covenant are placed on. It is a campaign level, which
no list of multiplayer maps has, and which the rotation refuses but as
co-op. So the gametype brings its map:

- In the menus, picking Glassed sets the lobby's map to the island, and
  picking any other gametype gives the host's own map back. A map picked
  while the gametype is Glassed is that map: it waits for the next gametype.
  The lobby after a match has no gametype, as after any game, so it is set up
  on the host's own map too: with none, the island would be co-op's level.
- A dedicated server's rotation, sv_map, a host's playlist and host_map take
  the island with Glassed, and refuse either without the other, in a line
  (server_gametypes.c's server_gametype_check_entry, which every reader of
  an entry calls).

Nothing new is sent: the map's name and the gametype go in the lobby's game
record, as for every game. A machine that joins without b30.map is told so
by the game's own missing map message (cache_files.c).

debug.network_test sets its map and gametype itself and comes through none of
this: "local:levels\b30\b30:glassed" plays as it did. Royale is left
as it was; its map would come the same way, by glassed_island_variant and
glassed_island_map_action taking its mode too.
*/

#include "cseries.h"
#include "cseries/errors.h"
#include "cache/cache_files.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "interface/player_ui.h"
#include "interface/ui_widget.h"
#include "main/main.h"
#include "networking/network_game_globals.h"
#include "networking/network_game_manager.h"
#include "networking/network_server_manager.h"
#include "network_standard.h"
#include "custom_edition_maps.h"
#include "mcc_ui_network.h"
#include "duel.h"
#include "game_modes.h"
#include "royale.h"
#include "server_gametypes.h"
#include "glassed_island.h"
#include <stdio.h>
#include <string.h>

/* network_server_manager.c */
struct network_game *network_game_server_get_game(struct network_game_server *server);
/* ui_widget_event_handler_functions.c */
short ui_widget_port_multiplayer_maps(char const *const **names, short *last_used);

#define GLASSED_ISLAND_LEVEL_SIZE 128

static struct
{
	/* the map the lobby had before the island was put in its place, for the
	next gametype (empty: none that another gametype plays) */
	char earlier[GLASSED_ISLAND_LEVEL_SIZE];
	/* the island was put there by the rule above (not chosen as Royale's) */
	boolean put;
	/* this server's gametype was picked in the menus */
	boolean picked;
	/* the last match of this server was Glassed: its gametype, as it ended */
	boolean played;
	struct game_variant played_variant;
	struct game_variant_options played_options;
} glassed_island;

/* ---------- the rules */

short glassed_island_map_action(
	boolean engine,
	boolean glassed,
	boolean royale,
	boolean enabled,
	boolean on_island,
	boolean put)
{
	/* (co-op, which plays the level as the campaign's) */
	if (!engine)
		return _glassed_island_map_kept;
	if (glassed)
		return on_island ? _glassed_island_map_kept : _glassed_island_map_put;
	/* (Royale's own map is the island too, if that is how it got there; and
	with neither Glassed nor Duel to play, a campaign level there is left as
	it always was) */
	if (on_island && (put || (enabled && !royale)))
		return _glassed_island_map_back;
	return _glassed_island_map_kept;
}

short glassed_island_entry_refusal(
	boolean glassed,
	boolean enabled,
	boolean legacy,
	boolean on_island)
{
	if (!glassed)
		return on_island ? _glassed_island_entry_campaign : _glassed_island_entry_plays;
	if (!enabled)
		return _glassed_island_entry_off;
	if (legacy)
		return _glassed_island_entry_legacy;
	return on_island ? _glassed_island_entry_plays : _glassed_island_entry_elsewhere;
}

/* ---------- what is asked */

boolean glassed_island_level(
	char const *level)
{
	return level && !_stricmp(level, GLASSED_ISLAND_LEVEL);
}

boolean glassed_island_present(
	void)
{
	static struct server_entry entry;
	char const *text = GLASSED_ISLAND_MAP ":glassed";

	return server_rotation_parse_entry(text, (int)strlen(text), &entry) &&
		(server_rotation_resolve(&entry), !entry.rejected[0] && entry.island);
}

boolean glassed_island_variant(
	struct game_variant const *variant,
	struct game_variant_options const *options)
{
	return game_modes_variant_mode(variant, options) == _game_mode_glassed;
}

boolean glassed_island_hosting(
	void)
{
	struct network_game_server *server = global_network_game_server_get();
	struct network_game *game = server ? network_game_server_get_game(server) : NULL;

	return game && glassed_island_variant(&game->variant, &game->variant_options);
}

boolean glassed_island_played(
	struct game_variant *variant,
	struct game_variant_options *options)
{
	if (!glassed_island.played || !glassed_island_variant(&glassed_island.played_variant, &glassed_island.played_options))
		return FALSE;
	*variant = glassed_island.played_variant;
	*options = glassed_island.played_options;
	return TRUE;
}

/* ---------- the lobby's map */

/* the map the lobby has, or the menus': with no server yet, and while an MCC
map waits for its package check (mcc_ui_network.c), when the lobby shows
another in its place */
static char const *glassed_island_map(
	void)
{
	struct network_game_server *server = global_network_game_server_get();
	char const *picked = main_get_multiplayer_map_name();

	if (server && (!picked || !picked[0] || !mcc_ui_network_map_pending(server)))
		return network_game_server_get_game(server)->map.name;
	return picked ? picked : "";
}

/* (a campaign level is co-op's, for no other gametype) */
static void glassed_island_earlier_keep(
	char const *level)
{
	if (!level[0] || strlen(level) >= sizeof(glassed_island.earlier) || custom_edition_maps_level_campaign(level))
		glassed_island.earlier[0] = 0;
	else if (level != glassed_island.earlier)
		snprintf(glassed_island.earlier, sizeof(glassed_island.earlier), "%s", level);
}

/* the host's own map: the one before the island, else the one played last */
static char const *glassed_island_earlier(
	void)
{
	char const *const *names;
	short last_used;

	if (glassed_island.earlier[0])
		return glassed_island.earlier;
	return ui_widget_port_multiplayer_maps(&names, &last_used) > 0 ? names[last_used] : "";
}

/* the lobby after the match (network_game_server_setup_game_from_playlist)
on the host's own map, not the island */
static void glassed_island_lobby_after_set(
	void)
{
	game_engine_override_map_name(glassed_island_earlier());
}

/* the map set as the menus set it (ui_widget_port_multiplayer_map_choose),
but for the one a player used last, which stays theirs */
static void glassed_island_map_set(
	char const *level)
{
	struct network_game_server *server = global_network_game_server_get();

	main_set_multiplayer_map_name(level);
	if (glassed_island_level(level))
		glassed_island_lobby_after_set();
	else
		game_engine_override_map_name(level);
	if (server)
		network_game_server_change_map_name(server, level);
}

/* the map made the gametype's: FALSE (said) if this machine has not the
island */
static boolean glassed_island_settle(
	struct game_variant const *variant,
	struct game_variant_options const *options)
{
	char const *level = glassed_island_map();
	char build[0x20];

	switch (glassed_island_map_action(variant->game_engine_index != game_engine_none,
		glassed_island_variant(variant, options), game_modes_variant_mode(variant, options) == _game_mode_royale,
		royale_glassed_enabled() || duel_enabled(), glassed_island_level(level), glassed_island.put))
	{
	case _glassed_island_map_put:
		if (!glassed_island_present())
		{
			error(_error_log, "glassed: this machine has not the island's map, maps/" GLASSED_ISLAND_MAP ".map");
			display_error_text_deferred(L"Glassed is played on\r\nThe Silent Cartographer.\r\nCopy b30.map into your\r\n"
				L"maps folder to host it.", NONE);
			return FALSE;
		}
		/* (as ui_widget_port_multiplayer_map_choose asks of every map) */
		if (global_network_game_server_get() && !network_game_is_splitscreen_local() &&
			!cache_files_map_plays_multiplayer(GLASSED_ISLAND_LEVEL, build))
		{
			cache_files_show_multiplayer_unavailable(GLASSED_ISLAND_LEVEL, build);
			return FALSE;
		}
		glassed_island_earlier_keep(level);
		glassed_island.put = TRUE;
		error(_error_log, "glassed: the lobby's map is the island (it was %s)", level);
		glassed_island_map_set(GLASSED_ISLAND_LEVEL);
		break;
	case _glassed_island_map_back:
		level = glassed_island_earlier();
		glassed_island.put = FALSE;
		if (level[0])
		{
			error(_error_log, "glassed: another gametype, and the lobby's map is %s again", level);
			glassed_island_map_set(level);
		}
		break;
	}
	return TRUE;
}

boolean glassed_island_gametype_chosen(
	struct game_variant const *variant,
	struct game_variant_options const *options)
{
	glassed_island.picked = TRUE;
	if (!glassed_island_settle(variant, options))
		return FALSE;
	/* (on the island already, by whatever way) */
	if (glassed_island_variant(variant, options))
		glassed_island_lobby_after_set();
	return TRUE;
}

boolean glassed_island_map_chosen(
	char const *level)
{
	if (!glassed_island.picked || !glassed_island_hosting() || !glassed_island_level(glassed_island_map()) ||
		glassed_island_level(level))
	{
		return FALSE;
	}
	glassed_island_earlier_keep(level);
	glassed_island_lobby_after_set();
	glassed_island.put = TRUE;
	error(_error_log, "glassed: the lobby stays on the island, %s kept for the next gametype", level);
	return TRUE;
}

void glassed_island_map_left(
	char const *level)
{
	char const *current = glassed_island_map();

	if (!glassed_island_level(level))
		return;
	/* (the map rule on, as a pick in the PC menus turns it on: a lobby they
	did not set up (the Xbox menus, a matchmaking host, the console before
	the first pick) is put right too) */
	glassed_island.picked = TRUE;
	if (!glassed_island_level(current))
	{
		glassed_island_earlier_keep(current);
		glassed_island.put = TRUE;
	}
	glassed_island_lobby_after_set();
}

/* ---------- a rotation's entry */

void glassed_island_check_entry(
	struct server_entry *entry,
	struct game_variant const *variant,
	struct game_variant_options const *options)
{
	/* (Glassed as it is written, whether it can be played here or not: where
	it cannot, its gametype is plain Slayer, which nobody asked for) */
	boolean glassed = variant->game_engine_index == game_engine_slayer && !variant->universal_variant.teams &&
		options->mode == _game_mode_glassed;
	/* (a dedicated server's server.game_mode; a host's lobby can change its
	own until it starts: glassed_island_variant, network_host_game.c) */
	boolean legacy = halo_server_mode() && !network_standard_server_hosted(NULL);

	if (entry->rejected[0])
		return;
	switch (glassed_island_entry_refusal(glassed, royale_glassed_enabled(), legacy, entry->island != 0))
	{
	case _glassed_island_entry_off:
		/* (a dedicated server reads game.glassed once, as it starts:
		sv_reload reads the server.* settings alone) */
		snprintf(entry->rejected, sizeof(entry->rejected), "%s", halo_server_mode() ?
			"Glassed is off (game.glassed = true in config.toml, then restart the server)" :
			"Glassed is off (game.glassed = true turns it on)");
		break;
	case _glassed_island_entry_legacy:
		snprintf(entry->rejected, sizeof(entry->rejected),
			"Glassed is not a Legacy game's (server.game_mode: openh1_60, say)");
		break;
	case _glassed_island_entry_elsewhere:
		snprintf(entry->rejected, sizeof(entry->rejected),
			"Glassed is played only on The Silent Cartographer (" GLASSED_ISLAND_MAP ":glassed)");
		break;
	case _glassed_island_entry_campaign:
		snprintf(entry->rejected, sizeof(entry->rejected), "%s is a campaign level (as co-op: %s:coop)",
			entry->map_name, entry->map);
		break;
	}
	/* (Duel as it is written, on any multiplayer map: where it cannot be
	played, its gametype is plain Slayer too, everyone at once with a pistol) */
	if (!entry->rejected[0] && variant->game_engine_index == game_engine_slayer && !variant->universal_variant.teams &&
		options->mode == _game_mode_duel)
	{
		if (!duel_enabled())
		{
			snprintf(entry->rejected, sizeof(entry->rejected), "%s", halo_server_mode() ?
				"Duel is off (game.duel = true in config.toml, then restart the server)" :
				"Duel is off (game.duel = true turns it on)");
		}
		else if (legacy)
		{
			snprintf(entry->rejected, sizeof(entry->rejected),
				"Duel is not a Legacy game's (server.game_mode: openh1_60, say)");
		}
	}
}

/* ---------- each frame */

void glassed_island_server_created(
	void)
{
	char const *level = main_get_multiplayer_map_name();

	/* (a match left before its lobby: the menus' map is still the island, and
	the new lobby would be set up on it with no gametype) */
	if (glassed_island.put && glassed_island_level(level))
	{
		level = glassed_island_earlier();
		if (level[0])
		{
			main_set_multiplayer_map_name(level);
			game_engine_override_map_name(level);
		}
	}
	glassed_island.picked = FALSE;
	glassed_island.put = FALSE;
	glassed_island.played = FALSE;
}

void glassed_island_update(
	void)
{
	struct network_game_server *server = global_network_game_server_get();
	struct network_game *game;
	struct game_variant variant;
	struct game_variant_options options;

	/* (the lobby after the match has none of it) */
	if (server && network_game_server_playing(server))
	{
		game = network_game_server_get_game(server);
		glassed_island.played = glassed_island_variant(&game->variant, &game->variant_options);
		glassed_island.played_variant = game->variant;
		glassed_island.played_options = game->variant_options;
	}
	if (!server || !glassed_island.picked || halo_server_mode() || !main_menu_is_loaded() ||
		network_game_server_playing(server) || network_game_server_port_start_sent(server))
	{
		return;
	}
	/* (an MCC map still checked: setting a map again would start its check
	over, each frame, as server_director.c's server_lobby_map_lost says) */
	if (mcc_ui_network_map_pending(server))
		return;
	game = network_game_server_get_game(server);
	variant = game->variant;
	options = game->variant_options;
	if (glassed_island_settle(&variant, &options))
		return;
	/* (Glassed turned on under a gametype of its own, with no island here:
	the Slayer it was until then) */
	options.mode = _game_mode_none;
	player_ui_set_game_variant(&variant);
	player_ui_set_game_variant_options(&options);
	network_game_server_change_game_variant(server, &variant);
}
