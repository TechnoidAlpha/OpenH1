/* glassed_island.h: Glassed's one map (port/linux/game/glassed_island.c) */
#ifndef HALO_GLASSED_ISLAND_H
#define HALO_GLASSED_ISLAND_H

struct game_variant;
struct game_variant_options;
struct server_entry;

/* The Silent Cartographer, a campaign level, and its map's own name */
#define GLASSED_ISLAND_LEVEL "levels\\b30\\b30"
#define GLASSED_ISLAND_MAP "b30"

/* what becomes of the map a host's lobby has */
enum
{
	_glassed_island_map_kept = 0,
	/* Glassed, on another map: the island in its place */
	_glassed_island_map_put,
	/* another gametype, on the island: the host's own map back */
	_glassed_island_map_back
};

/* why a rotation's entry or a host's change cannot be played */
enum
{
	_glassed_island_entry_plays = 0,
	/* Glassed, with game.glassed off */
	_glassed_island_entry_off,
	/* Glassed, in a Legacy game (which plays its gametype as Slayer) */
	_glassed_island_entry_legacy,
	/* Glassed, on another map */
	_glassed_island_entry_elsewhere,
	/* another gametype, on the island */
	_glassed_island_entry_campaign
};

/* the pure parts (tools/harness/tests/test_glassed_island.py); enabled:
game.glassed or game.duel on */
short glassed_island_map_action(boolean engine, boolean glassed, boolean royale, boolean enabled, boolean on_island,
	boolean put);
short glassed_island_entry_refusal(boolean glassed, boolean enabled, boolean legacy, boolean on_island);

/* whether the level is the island, and whether this machine has its map */
boolean glassed_island_level(char const *level);
boolean glassed_island_present(void);
/* whether a gametype is Glassed as the game plays it now (its options'
mode, free for all Slayer, game.glassed on, no Legacy game) */
boolean glassed_island_variant(struct game_variant const *variant, struct game_variant_options const *options);
/* whether the game this machine hosts, its lobby's or the one played, is
Glassed */
boolean glassed_island_hosting(void);
/* the gametype of this server's last match, if that was Glassed: the lobby
after it has none */
boolean glassed_island_played(struct game_variant *variant, struct game_variant_options *options);

/* the menus' (source/interface/ui_widget_event_handler_functions.c): a
gametype about to be the lobby's, its map set first. FALSE (said) if it is
Glassed and this machine has no island */
boolean glassed_island_gametype_chosen(struct game_variant const *variant, struct game_variant_options const *options);
/* ... a map chosen while the lobby's gametype is Glassed: TRUE, the map kept
for the gametype picked next, the lobby's left on the island; FALSE, the map
the caller's to set */
boolean glassed_island_map_chosen(char const *level);
/* a lobby's map about to become level, by a host's change of both
(network_host_game.c): the map left for the island kept, as above, and the
lobby put right from then on as if Glassed was picked in the menus */
void glassed_island_map_left(char const *level);

/* a rotation's entry, resolved, with its gametype built: rejected, and why,
if it is Glassed somewhere else or something else on the island, or Glassed
or Duel where it is off or the server's games are Legacy */
void glassed_island_check_entry(struct server_entry *entry, struct game_variant const *variant,
	struct game_variant_options const *options);

/* a server made, before its lobby is set up (network_server_manager.c); and
each frame: the lobby of a host who picked its gametype in the menus put
right, if a setting changed under it (game.glassed, GAME MODE) */
void glassed_island_server_created(void);
void glassed_island_update(void);

#endif
