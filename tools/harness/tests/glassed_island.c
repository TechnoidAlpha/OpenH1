/*
GLASSED_ISLAND.C (test)

Glassed's one map (port/linux/game/glassed_island.c): the whole module, with
what calls it taken from the game's sources: the menus' choosers
(ui_widget_event_handler_functions.c), the rotation's check of a map's kind
(server_rotation.c), a host's change of game, playlist and lists
(network_host_game.c), the lobby set up again after a match (game_engine.c's
stage, network_server_manager.c) and the lobby's words (lobby_menu.inc). The
server, its game record, an MCC map's package check and the maps on disk are
written down here. test_glassed_island.py takes the code (under_test_types.inc,
under_test.inc).
*/

#include <strings.h>
#include <wchar.h>

#include "harness.h"

#define NUMBEROF(array) ((int)(sizeof(array) / sizeof((array)[0])))
#define _stricmp strcasecmp
#define SET_FLAG(flags, bit, on) ((on) ? ((flags) |= FLAG(bit)) : ((flags) &= ~FLAG(bit)))
#define csmemcpy memcpy
#define csmemcmp memcmp
#define csstrcpy strcpy
#define csstrncpy strncpy
#define ustrncpy wcsncpy
#define NETWORK_GAME_NAME_LENGTH 32
#define MAXIMUM_MACHINE_NAME_LENGTH 32
#define MAXIMUM_NETWORK_PLAYER_COUNT 16
#define HALO_PORT_MAXIMUM_NETWORK_PLAYERS 128

struct game_variant;
struct game_variant_options;
struct network_game_server;

#include "under_test_types.inc"

/* ---------- the game's record and its gametypes */

struct universal_variant { boolean teams; long score_to_win; };
struct game_variant { long game_engine_index; struct universal_variant universal_variant; };
struct game_variant_options { byte mode; byte glassed_squad; short time_limit; };
struct network_game
{
	struct { char name[128]; long version; } map;
	wchar_t name[NETWORK_GAME_NAME_LENGTH];
	short minimum_players, maximum_players, maximum_teams;
	struct game_variant variant;
	struct game_variant_options variant_options;
};
struct network_game_server { struct network_game game; boolean playing, start_sent; };

static struct network_game_server test_server;
static boolean server_there, server_mode, main_menu = TRUE;
static boolean glassed_on = TRUE, duel_on = TRUE, standard = TRUE, splitscreen, build_plays = TRUE;
/* (maps/b30.map) */
static boolean island_here = TRUE;
static struct game_variant menus_variant;
static struct game_variant_options menus_options;
static boolean menus_specified;
/* (game_engine.c's: what the lobby is set up from after a game) */
struct game_engine_stage { char map_name[64]; struct game_variant variant; };
static struct game_engine_stage global_stage;
#define stage_map global_stage.map_name
static char main_map[128], last_used_map[128];
/* an MCC map set in the lobby waits for its package check
(mcc_ui_network.inl): the map, and the checks started */
static char waiting_map[128];
static boolean package_checked;
static long checks;
static long messages, sounds, map_changes, unavailable;
static char logged[8192];

static struct network_game_server *global_network_game_server_get(void) { return server_there ? &test_server : NULL; }
static struct network_game *network_game_server_get_game(struct network_game_server *server) { return &server->game; }
static boolean network_game_server_playing(struct network_game_server *server) { return server->playing; }
static boolean network_game_server_port_start_sent(struct network_game_server *server) { return server->start_sent; }
static boolean halo_server_mode(void) { return server_mode; }
static boolean main_menu_is_loaded(void) { return main_menu; }
static boolean royale_glassed_enabled(void) { return glassed_on; }
static boolean duel_enabled(void) { return duel_on; }
static boolean network_standard_hosting(void) { return standard; }
static boolean network_coop_active(void) { return FALSE; }
static char const *server_director_first_level(void) { return NULL; }
static long network_standard_server_hosted(boolean *opence) { return standard ? 60 : 0; }
static boolean network_game_is_splitscreen_local(void) { return splitscreen; }
static boolean cache_files_map_plays_multiplayer(char const *level, char build[0x20]) { return build_plays; }
static void cache_files_show_multiplayer_unavailable(char const *level, char const *build) { unavailable++; }
static void display_error_text_deferred(wchar_t const *text, short controller) { messages++; }
static void ui_play_audio_feedback_sound(short sound) { sounds++; }
static void main_set_multiplayer_map_name(char const *level) { snprintf(main_map, sizeof(main_map), "%s", level); }
static char *main_get_multiplayer_map_name(void) { return main_map; }
void game_engine_override_map_name(char const *map_name);
static boolean mcc_level(char const *level) { return !strncmp(level, "mcc_maps\\", 9); }
static short mcc_maps_find(char const *level) { return mcc_level(level) ? 0 : NONE; }
static boolean mcc_maps_campaign(short index) { return FALSE; }
static boolean mcc_ui_network_map_pending(struct network_game_server *server) { return server && waiting_map[0]; }
static void network_game_server_change_map_name(struct network_game_server *server, char const *level)
{
	CHECK(!server->playing && !server->start_sent, "the map changed in a game");
	CHECK(level[0], "no map set");
	map_changes++;
	/* (mcc_ui_network_defer_map: any map set ends the check, an MCC one
	starts its own) */
	waiting_map[0] = 0;
	if (mcc_level(level) && !package_checked)
	{
		checks++;
		snprintf(waiting_map, sizeof(waiting_map), "%s", level);
		return;
	}
	snprintf(server->game.map.name, sizeof(server->game.map.name), "%s", level);
}
static void player_ui_set_game_variant(struct game_variant const *variant)
{
	menus_variant = *variant;
	menus_specified = TRUE;
	memset(&menus_options, 0, sizeof(menus_options));
}
static void player_ui_set_game_variant_options(struct game_variant_options const *options) { menus_options = *options; }
static struct game_variant_options const *player_ui_get_game_variant_options(void) { return &menus_options; }
static boolean player_ui_game_variant_specified(struct game_variant *variant)
{
	if (menus_specified)
		*variant = menus_variant;
	return menus_specified;
}
static void game_variant_options_default(struct game_variant const *variant, struct game_variant_options *options)
{
	memset(options, 0, sizeof(*options));
}
/* (network_game_server_setup_game_from_playlist's) */
static boolean mcc_ui_network_restart_settings(struct network_game_server *server) { return FALSE; }
static void network_event(char const *format, ...) {}
static void network_game_generate_local_machine_name(wchar_t *name) {}
static void map_share_level_name_choose(char *name, unsigned long size) {}
static unsigned long cache_files_map_version(char const *name) { return 1; }
static void network_game_server_port_settings_apply(struct network_game_server *server) {}
static void network_game_server_open_game(struct network_game_server *server) {}
static void network_game_server_change_game_variant(struct network_game_server *server, struct game_variant *variant)
{
	server->game.variant = *variant;
	server->game.variant_options = menus_options;
}

/* (game_modes_variant_mode's rules for the modes asked of here) */
static short game_modes_variant_mode(struct game_variant const *variant, struct game_variant_options const *options)
{
	if (variant->game_engine_index != game_engine_slayer || variant->universal_variant.teams || !standard)
		return _game_mode_none;
	return (options->mode == _game_mode_glassed && !glassed_on) || (options->mode == _game_mode_duel && !duel_on) ?
		_game_mode_none : options->mode;
}

#define _error_log 0
#define _error_silent 1
static void error(int kind, char const *format, ...)
{
	size_t length = strlen(logged);
	va_list list;

	va_start(list, format);
	vsnprintf(logged + length, sizeof(logged) - length, format, list);
	va_end(list);
	length = strlen(logged);
	snprintf(logged + length, sizeof(logged) - length, "\n");
}
#define console_warning(...) error(0, __VA_ARGS__)

static char const *const multiplayer_levels[] =
{
	"levels\\test\\beavercreek\\beavercreek", "levels\\test\\bloodgulch\\bloodgulch", "levels\\test\\chillout\\chillout"
};
#define BLOOD_GULCH multiplayer_levels[1]
#define CHILL_OUT multiplayer_levels[2]
static short ui_widget_port_multiplayer_maps(char const *const **names, short *last_used)
{
	short index;

	*names = multiplayer_levels;
	*last_used = 0;
	for (index = 0; index < NUMBEROF(multiplayer_levels); index++)
	{
		if (!strcmp(multiplayer_levels[index], last_used_map))
			*last_used = index;
	}
	return NUMBEROF(multiplayer_levels);
}
static void saved_game_file_remember_last_used_multiplayer_map(char const *level)
{
	snprintf(last_used_map, sizeof(last_used_map), "%s", level);
}
static boolean custom_edition_maps_level_campaign(char const *level)
{
	return !strncmp(level, "levels\\", 7) && strncmp(level, "levels\\test\\", 12);
}

/* ---------- the gametypes picked: their place in this table */

static struct { struct game_variant variant; struct game_variant_options options; } gametypes[] =
{
	{ { game_engine_slayer, { FALSE, 25 } }, { _game_mode_none } },
	{ { game_engine_slayer, { FALSE, 15 } }, { _game_mode_glassed } },
	{ { game_engine_ctf, { TRUE, 3 } }, { _game_mode_none } },
	{ { game_engine_slayer, { FALSE, 15 } }, { _game_mode_royale } },
	{ { game_engine_slayer, { FALSE, 3 } }, { _game_mode_duel } },
};
enum { SLAYER, GLASSED, CTF, ROYALE, DUEL };
/* (a saved game file's index, its valid bit the sign of the game's 32 bit
long) */
#define PICK(index) ((long)(0x80000000UL | (index)))
static boolean playlist_profile_get(long profile, struct game_variant *variant)
{
	*variant = gametypes[profile & 0xFF].variant;
	return TRUE;
}
static boolean playlist_profile_get_options(long profile, struct game_variant_options *options)
{
	*options = gametypes[profile & 0xFF].options;
	return TRUE;
}
static boolean saved_game_file_get_path_to_enclosing_directory(long profile, char *path) { path[0] = 0; return TRUE; }
static void saved_game_file_remember_last_used_multiplayer_variant_directory(char const *path) {}

/* ---------- a rotation's entry */

static int server_rotation_parse_entry(char const *text, int length, struct server_entry *entry);
static void server_rotation_resolve(struct server_entry *entry);

/* a gametype built by its rotation name */
static boolean server_gametype_build(char const *gametype, struct server_rule const *rules, long rule_count,
	struct game_variant *variant, struct game_variant_options *options, char *reason, long reason_size)
{
	short index = !strncmp(gametype, "glassed", 7) || !strcmp(gametype, "saved=ours") ? GLASSED :
		!strcmp(gametype, "ctf") ? CTF : !strcmp(gametype, "royale") ? ROYALE : !strncmp(gametype, "duel", 4) ? DUEL : SLAYER;

	*variant = gametypes[index].variant;
	*options = gametypes[index].options;
	/* (glassed+teams=1: Slayer's engine with Glassed's mode, on teams; and
	duel+teams=1) */
	if (!strcmp(gametype, "glassed_teams") || !strcmp(gametype, "duel_teams"))
		variant->universal_variant.teams = TRUE;
	return TRUE;
}

/* ---------- a host's change of game */

static char playlist_text[256];
static unsigned long now;
static unsigned long system_milliseconds(void) { return now; }
static char const *config_string(char const *name) { return playlist_text; }
static boolean network_host_controls_restart(void) { return TRUE; }
static void distributed_send_notice(char const *notice) {}
static void network_host_rules_apply_waiting(struct game_variant *variant, boolean lobby) {}
static boolean network_host_rules_waiting(void) { return FALSE; }
static void host_game_notice_text(struct server_entry const *entry, char *text, long size) { text[0] = 0; }
static void host_game_gametype_shown(char const *gametype, struct server_rule const *rules, long rule_count,
	wchar_t *text, short size)
{
	text[0] = 0;
}
static void server_rotation_parse(char const *text, struct server_rotation *rotation);

/* (two maps, two gametypes, and two the player saved) */
static int server_maps_each(void (*each)(void *context, char const *name, char const *level, char const *kind),
	void *context)
{
	each(context, "bloodgulch", "levels\\test\\bloodgulch\\bloodgulch", "xbox");
	each(context, "chillout", "levels\\test\\chillout\\chillout", "xbox");
	return 2;
}
static char const *server_gametype_builtin_name(long index) { return index == 0 ? "slayer" : index == 1 ? "ctf" : NULL; }
static short server_gametype_saved_list(char (*names)[SERVER_GAMETYPE_SIZE], wchar_t (*shown)[SERVER_GAMETYPE_SHOWN_SIZE],
	short maximum)
{
	strcpy(names[0], "saved=ours");
	strcpy(names[1], "saved=slayer");
	shown[0][0] = shown[1][0] = 0;
	return 2;
}

/* ---------- the lobby's words */

/* (the game's %s is of wide characters) */
static int usnprintf(wchar_t *text, long size, wchar_t const *format, ...)
{
	wchar_t wide[64];
	long from, to = 0;
	va_list list;
	int length;

	for (from = 0; format[from] && to < NUMBEROF(wide) - 2; from++)
	{
		if (from && format[from - 1] == L'%' && format[from] == L's')
			wide[to++] = L'l';
		wide[to++] = format[from];
	}
	wide[to] = 0;
	va_start(list, format);
	length = vswprintf(text, (size_t)size, wide, list);
	va_end(list);
	return length;
}
#define ustrlen wcslen

#include "under_test.inc"

/* an entry's text: "[custom_maps\]map[:gametype]" */
static int server_rotation_parse_entry(char const *text, int length, struct server_entry *entry)
{
	char const *colon;

	memset(entry, 0, sizeof(*entry));
	snprintf(entry->text, sizeof(entry->text), "%s", text);
	entry->map_kind = _server_map_name;
	if (!strncmp(text, "custom_maps\\", 12))
	{
		entry->map_kind = _server_map_custom;
		text += 12;
	}
	colon = strchr(text, ':');
	snprintf(entry->map_name, sizeof(entry->map_name), "%.*s", colon ? (int)(colon - text) : (int)strlen(text), text);
	snprintf(entry->map, sizeof(entry->map), "%s", entry->map_name);
	snprintf(entry->level, sizeof(entry->level), "levels\\test\\%s\\%s", entry->map_name, entry->map_name);
	snprintf(entry->gametype, sizeof(entry->gametype), "%s", colon ? colon + 1 : "slayer");
	return 1;
}

/* a playlist's: its entries, "," between them */
static void server_rotation_parse(char const *text, struct server_rotation *rotation)
{
	memset(rotation, 0, sizeof(*rotation));
	while (*text)
	{
		char one[64];
		int length = (int)strcspn(text, ",");

		snprintf(one, sizeof(one), "%.*s", length, text);
		server_rotation_parse_entry(one, length, &rotation->entries[rotation->count++]);
		text += length + (text[length] == ',');
	}
}

/* the maps on disk: a30 and b30 campaign levels, the rest multiplayer's */
static void server_rotation_resolve(struct server_entry *entry)
{
	boolean campaign = !strcmp(entry->map_name, "a30") || !strcmp(entry->map_name, "b30");

	if (entry->rejected[0])
		return;
	if (!strcmp(entry->map_name, "b30") && !island_here)
	{
		snprintf(entry->rejected, sizeof(entry->rejected), "there is no map b30");
		entry->map_missing = 1;
		return;
	}
	server_rotation_check_kind(entry, campaign ? 0 : 1, entry->map_kind == _server_map_custom ? 609 : 5);
}

/* ---------- the cases */

static char const *lobby_map(void) { return test_server.game.map.name; }

/* the lobby is on the level, and so is what it is set up from after the game
(the main menu's name and the stage) */
#define CHECK_MAP(level, ...) \
	do \
	{ \
		CHECK(!strcmp(lobby_map(), level), __VA_ARGS__); \
		CHECK(!strcmp(main_map, level) && !strcmp(stage_map, level), "the next round's map is %s, %s", main_map, stage_map); \
	} while (0)

/* the lobby is on the island, and the one after its match on the host's own
map */
#define CHECK_ISLAND(own, ...) \
	do \
	{ \
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), __VA_ARGS__); \
		CHECK(!strcmp(main_map, GLASSED_ISLAND_LEVEL), "the menus' map is %s", main_map); \
		CHECK(!strcmp(stage_map, own), "the lobby after it is set up on %s", stage_map); \
	} while (0)

/* a server made by the menus (network_game_start_new_server), its lobby set
up from the menus' map, with no gametype */
static void new_server(void)
{
	menus_specified = FALSE;
	game_engine_playlist_next(0, 0, 2);
	memset(&test_server, 0, sizeof(test_server));
	waiting_map[0] = 0;
	server_there = TRUE;
	glassed_island_server_created();
	CHECK(network_game_server_setup_game_from_playlist(&test_server), "no lobby");
	main_set_multiplayer_map_name(stage_map);
}

/* a game hosted from the menus, its map picked */
static void host(short map)
{
	new_server();
	CHECK(ui_widget_port_multiplayer_map_choose(map), "the map refused");
}

/* the lobby's game started, and played */
static void play(void)
{
	test_server.start_sent = test_server.playing = TRUE;
	main_set_multiplayer_map_name(test_server.game.map.name);
	glassed_island_update();
}

/* ... and the lobby again after it (network_game_server_reset_to_pregame),
its settings sent to every machine, the host's own too */
static void lobby_again(void)
{
	test_server.start_sent = test_server.playing = FALSE;
	CHECK(network_game_server_setup_game_from_playlist(&test_server), "no lobby");
	main_set_multiplayer_map_name(test_server.game.map.name);
	glassed_island_update();
	glassed_island_update();
}

/* an MCC map's package checked: the lobby's map, if it still waits */
static void package_check_ends(void)
{
	char level[sizeof(waiting_map)];

	snprintf(level, sizeof(level), "%s", waiting_map);
	package_checked = TRUE;
	if (level[0])
		network_game_server_change_map_name(&test_server, level);
}

/* the maps Host Controls lists for a gametype */
static char const *map_names(short gametype)
{
	static char text[256];
	struct host_game_map const *maps;
	short count = network_host_game_gametype_maps(gametype, &maps), index;

	text[0] = 0;
	for (index = 0; index < count; index++)
		snprintf(text + strlen(text), sizeof(text) - strlen(text), "%s ", maps[index].name);
	return text;
}

/* an entry read as a rotation's: why it is rejected ("": it plays) */
static char const *entry_refused(char const *text)
{
	static struct server_entry entry;

	server_rotation_parse_entry(text, (int)strlen(text), &entry);
	server_rotation_resolve(&entry);
	server_gametype_check_entry(&entry);
	if (!entry.rejected[0] && entry.island)
		CHECK(!strcmp(entry.level, GLASSED_ISLAND_LEVEL), "the island's level is %s", entry.level);
	return entry.rejected;
}

static struct network_game game_of(short gametype, byte squad, long score, short minutes)
{
	struct network_game game;

	memset(&game, 0, sizeof(game));
	game.variant = gametypes[gametype].variant;
	game.variant_options = gametypes[gametype].options;
	game.variant_options.glassed_squad = squad;
	game.variant.universal_variant.score_to_win = score;
	game.variant_options.time_limit = minutes;
	return game;
}

static wchar_t const *limits(struct network_game game)
{
	static wchar_t text[96];

	lobby_board_limits_text(&game, text, NUMBEROF(text));
	return text;
}

static wchar_t const *description(struct network_game game)
{
	static wchar_t text[160];

	lobby_gametype_description(&game, text, NUMBEROF(text));
	return text;
}

/* the words as a failed check prints them (what is not ASCII "?") */
static char const *plain(wchar_t const *words)
{
	static char text[160];
	long index;

	for (index = 0; words[index] && index < NUMBEROF(text) - 1; index++)
		text[index] = words[index] < 127 ? (char)words[index] : '?';
	text[index] = 0;
	return text;
}

#define CHECK_WORDS(shown, wanted, who) CHECK(!wcscmp(shown, wanted), "%s: %s", who, plain(shown))

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("pick")
	{
		host(1);
		CHECK_MAP(BLOOD_GULCH, "the map picked is not the lobby's: %s", lobby_map());
		CHECK(ui_widget_port_gametype_choose(PICK(GLASSED)), "Glassed refused");
		CHECK_ISLAND(BLOOD_GULCH, "Glassed on %s", lobby_map());
		CHECK(test_server.game.variant_options.mode == _game_mode_glassed, "the gametype not set");
		CHECK(!strcmp(last_used_map, BLOOD_GULCH), "the island kept as the map used last (%s)", last_used_map);
		/* (and Glassed again: nothing to change) */
		map_changes = 0;
		CHECK(ui_widget_port_gametype_choose(PICK(GLASSED)) && !map_changes, "Glassed again set the map again");
		return 0;
	}
	CASE("map-back")
	{
		short index;

		for (index = 0; index < NUMBEROF(gametypes); index++)
		{
			if (index == GLASSED)
				continue;
			host(2);
			/* (the map used last is another by now) */
			snprintf(last_used_map, sizeof(last_used_map), "%s", BLOOD_GULCH);
			ui_widget_port_gametype_choose(PICK(GLASSED));
			CHECK_ISLAND(CHILL_OUT, "Glassed on %s", lobby_map());
			CHECK(ui_widget_port_gametype_choose(PICK(index)), "gametype %d refused", index);
			CHECK_MAP(CHILL_OUT, "gametype %d after Glassed on %s", index, lobby_map());
		}
		/* (a campaign level before it, co-op's: the map used last) */
		host(1);
		network_game_server_change_map_name(&test_server, "levels\\a30\\a30");
		ui_widget_port_gametype_choose(PICK(GLASSED));
		ui_widget_port_gametype_choose(PICK(SLAYER));
		CHECK_MAP(BLOOD_GULCH, "Slayer on %s", lobby_map());
		return 0;
	}
	CASE("map-while-glassed")
	{
		host(1);
		ui_widget_port_gametype_choose(PICK(GLASSED));
		CHECK(ui_widget_port_multiplayer_map_choose(2), "the map refused");
		CHECK_ISLAND(CHILL_OUT, "a map picked took Glassed to %s", lobby_map());
		ui_widget_port_gametype_choose(PICK(CTF));
		CHECK_MAP(CHILL_OUT, "the map picked last not CTF's: %s", lobby_map());
		CHECK(ui_widget_port_multiplayer_map_choose(1), "the map refused");
		CHECK_MAP(BLOOD_GULCH, "CTF's map not changed: %s", lobby_map());
		return 0;
	}
	CASE("others-untouched")
	{
		short index;

		for (index = 0; index < NUMBEROF(gametypes); index++)
		{
			if (index == GLASSED)
				continue;
			host(1);
			map_changes = 0;
			CHECK(ui_widget_port_gametype_choose(PICK(index)), "gametype %d refused", index);
			glassed_island_update();
			CHECK(!map_changes, "gametype %d changed the map", index);
			CHECK_MAP(BLOOD_GULCH, "gametype %d on %s", index, lobby_map());
		}
		/* co-op on the island, the campaign's own */
		host(1);
		ui_widget_port_gametype_choose(PICK(SLAYER));
		memset(&test_server.game.variant, 0, sizeof(test_server.game.variant));
		snprintf(test_server.game.map.name, sizeof(test_server.game.map.name), "%s", GLASSED_ISLAND_LEVEL);
		map_changes = 0;
		glassed_island_update();
		CHECK(!map_changes, "co-op taken off the island");
		return 0;
	}
	CASE("both-off")
	{
		/* a lobby on the level by co-op's way, and a gametype picked: with
		neither Glassed nor Duel on it stays, as it did before them; with
		either it is not played there */
		static struct { boolean glassed, duel; short gametype; boolean stays; } const lobbies[] =
		{
			{ FALSE, FALSE, SLAYER, TRUE }, { FALSE, FALSE, CTF, TRUE }, { FALSE, FALSE, DUEL, TRUE },
			{ FALSE, TRUE, DUEL, FALSE }, { TRUE, TRUE, DUEL, FALSE }, { TRUE, FALSE, SLAYER, FALSE },
		};
		short index;

		for (index = 0; index < NUMBEROF(lobbies); index++)
		{
			host(1);
			glassed_on = lobbies[index].glassed;
			duel_on = lobbies[index].duel;
			main_set_multiplayer_map_name(GLASSED_ISLAND_LEVEL);
			network_game_server_change_map_name(&test_server, GLASSED_ISLAND_LEVEL);
			map_changes = 0;
			CHECK(ui_widget_port_gametype_choose(PICK(lobbies[index].gametype)), "gametype refused");
			glassed_island_update();
			CHECK(!lobbies[index].stays || !map_changes, "with both off, lobby %d's map changed", index);
			CHECK(lobbies[index].stays || !strcmp(lobby_map(), BLOOD_GULCH), "lobby %d's gametype left on the island", index);
		}
		return 0;
	}
	CASE("lobby-after")
	{
		char reason[160] = "";

		/* the menus' Glassed, its match played */
		host(2);
		ui_widget_port_gametype_choose(PICK(GLASSED));
		play();
		lobby_again();
		CHECK_MAP(CHILL_OUT, "the lobby after the match on %s", lobby_map());
		CHECK(!network_host_game_cooperative() && network_host_game_hosting(), "the lobby after the match is co-op's");
		/* (no gametype, as after any game: the host picks again) */
		CHECK(!test_server.game.variant.game_engine_index, "a gametype after the match");
		CHECK(ui_widget_port_gametype_choose(PICK(GLASSED)), "refused");
		CHECK_ISLAND(CHILL_OUT, "Glassed again on %s", lobby_map());
		/* a map picked while it is Glassed: that one after it */
		CHECK(ui_widget_port_multiplayer_map_choose(1), "refused");
		play();
		lobby_again();
		CHECK_MAP(BLOOD_GULCH, "the map picked is not the lobby's after it: %s", lobby_map());
		/* the playlist goes on from there */
		ui_widget_port_gametype_choose(PICK(GLASSED));
		play();
		lobby_again();
		snprintf(playlist_text, sizeof(playlist_text), "chillout:ctf");
		CHECK(network_host_game_lobby_take(FALSE), "the playlist stopped after the match");
		CHECK(!strcmp(lobby_map(), CHILL_OUT) && test_server.game.variant.game_engine_index == game_engine_ctf,
			"the playlist's game on %s", lobby_map());
		playlist_text[0] = 0;
		/* a match left for the main menu, and a game hosted again */
		host(1);
		ui_widget_port_gametype_choose(PICK(GLASSED));
		play();
		new_server();
		CHECK_MAP(BLOOD_GULCH, "a new lobby after a match left on %s", lobby_map());
		CHECK(!network_host_game_cooperative(), "a new lobby is co-op's");
		/* ... the level a co-op game's own, left there */
		main_set_multiplayer_map_name(GLASSED_ISLAND_LEVEL);
		new_server();
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), "co-op's level not kept: %s", lobby_map());
		/* (Glassed picked there: the host's own map after it all the same) */
		CHECK(ui_widget_port_gametype_choose(PICK(GLASSED)), "refused");
		play();
		lobby_again();
		CHECK_MAP(BLOOD_GULCH, "Glassed picked on the level, and after it %s", lobby_map());
		/* a host_map's Glassed, the level the menus' before it */
		main_set_multiplayer_map_name(GLASSED_ISLAND_LEVEL);
		new_server();
		network_game_server_change_map_name(&test_server, CHILL_OUT);
		CHECK(network_host_game_change("b30:glassed", _host_game_now, NONE, reason, sizeof(reason)), "refused: %s", reason);
		play();
		lobby_again();
		CHECK_MAP(CHILL_OUT, "host_map's Glassed, and after it %s", lobby_map());
		return 0;
	}
	CASE("played-again")
	{
		char reason[160] = "";

		/* a Glassed of the host's own, for squads of four */
		gametypes[GLASSED].options.glassed_squad = 4;
		host(2);
		ui_widget_port_gametype_choose(PICK(GLASSED));
		play();
		/* Restart round */
		lobby_again();
		network_host_game_lobby_take(TRUE);
		CHECK(glassed_island_hosting() && !strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), "the round started over on %s",
			lobby_map());
		CHECK(test_server.game.variant_options.glassed_squad == 4, "the round started over with other options");
		/* ... and the lobby after that one on the host's own map still */
		play();
		lobby_again();
		CHECK_MAP(CHILL_OUT, "the lobby after both on %s", lobby_map());
		/* (a match ended as any: nothing taken) */
		CHECK(!network_host_game_lobby_take(FALSE) && !test_server.game.variant.game_engine_index, "a round not asked for");
		/* MAPS' CURRENT, now */
		ui_widget_port_gametype_choose(PICK(GLASSED));
		play();
		CHECK(network_host_game_change("b30", _host_game_now, NONE, reason, sizeof(reason)), "refused: %s", reason);
		lobby_again();
		CHECK(network_host_game_lobby_take(TRUE) && glassed_island_hosting(), "the same map again refused");
		CHECK(test_server.game.variant_options.glassed_squad == 4, "the same map again with other options");
		/* ... after the game, as the next one */
		play();
		CHECK(network_host_game_change("b30", _host_game_after, NONE, reason, sizeof(reason)), "refused: %s", reason);
		lobby_again();
		CHECK(network_host_game_lobby_take(FALSE) && glassed_island_hosting(), "the same map after the game refused");
		CHECK(test_server.game.variant_options.glassed_squad == 4, "the same map after the game with other options");
		/* a game of one machine: its round starts over, and is not taken after it */
		splitscreen = TRUE;
		play();
		lobby_again();
		CHECK(!network_host_game_lobby_take(FALSE) && !glassed_island_hosting(), "an offline game not asked for");
		CHECK(network_host_game_lobby_take(TRUE) && glassed_island_hosting() &&
			!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), "the offline round started over on %s", lobby_map());
		splitscreen = FALSE;
		/* another gametype's round: left as it was */
		ui_widget_port_gametype_choose(PICK(SLAYER));
		play();
		lobby_again();
		map_changes = 0;
		CHECK(!network_host_game_lobby_take(TRUE) && !map_changes, "Slayer's round started over as Glassed");
		/* a server made since */
		ui_widget_port_gametype_choose(PICK(GLASSED));
		play();
		new_server();
		CHECK(!network_host_game_lobby_take(TRUE), "another server's match started over");
		return 0;
	}
	CASE("mcc-map")
	{
		char const *mcc = "mcc_maps\\2898867177\\Lava_Lab";
		short index;

		/* an MCC map picked, still checked: the lobby shows another */
		host(1);
		CHECK(ui_widget_port_mcc_multiplayer_map_choose(mcc), "refused");
		CHECK(!strcmp(lobby_map(), BLOOD_GULCH) && checks == 1, "%ld checks, the lobby on %s", checks, lobby_map());
		CHECK(ui_widget_port_gametype_choose(PICK(GLASSED)), "Glassed refused");
		CHECK_ISLAND(mcc, "Glassed on %s", lobby_map());
		CHECK(!waiting_map[0], "the check goes on under Glassed");
		/* another gametype: the MCC map, checked once, however many frames */
		checks = 0;
		CHECK(ui_widget_port_gametype_choose(PICK(CTF)), "CTF refused");
		for (index = 0; index < 100; index++)
			glassed_island_update();
		CHECK(checks == 1 && !strcmp(waiting_map, mcc), "%ld checks started, of \"%s\"", checks, waiting_map);
		/* (Glassed again before it ends: the island, and no check) */
		CHECK(ui_widget_port_gametype_choose(PICK(GLASSED)), "Glassed refused");
		CHECK(!waiting_map[0], "the check goes on under Glassed again");
		CHECK_ISLAND(mcc, "Glassed on %s", lobby_map());
		ui_widget_port_gametype_choose(PICK(CTF));
		package_check_ends();
		glassed_island_update();
		CHECK_MAP(mcc, "CTF on %s", lobby_map());
		/* picked while it is Glassed: the lobby stays */
		ui_widget_port_gametype_choose(PICK(GLASSED));
		ui_widget_port_multiplayer_map_choose(1);
		CHECK(ui_widget_port_mcc_multiplayer_map_choose(mcc), "refused");
		CHECK_ISLAND(mcc, "an MCC map took Glassed to %s", lobby_map());
		/* Glassed turned on under its own gametype while the map is checked:
		once the check has ended */
		host(1);
		package_checked = FALSE;
		ui_widget_port_mcc_multiplayer_map_choose(mcc);
		glassed_on = FALSE;
		ui_widget_port_gametype_choose(PICK(GLASSED));
		glassed_on = TRUE;
		map_changes = 0;
		glassed_island_update();
		CHECK(!map_changes && waiting_map[0], "the map changed while it was checked");
		package_check_ends();
		glassed_island_update();
		CHECK_ISLAND(mcc, "Glassed on %s", lobby_map());
		return 0;
	}
	CASE("lists")
	{
		struct host_game_gametype const *gametypes;
		short count;

		/* Host Controls' MAPS: the island alone for Glassed, a saved one
		too, and never for another */
		duel_on = FALSE;
		host(1);
		ui_widget_port_gametype_choose(PICK(SLAYER));
		count = network_host_game_gametypes(&gametypes);
		CHECK(count == 5 && !strcmp(gametypes[2].name, "glassed"), "%d gametypes, the third %s", count, gametypes[2].name);
		CHECK(!strcmp(map_names(0), "bloodgulch chillout "), "Slayer's maps: %s", map_names(0));
		CHECK(!strcmp(map_names(2), "b30 "), "Glassed's maps: %s", map_names(2));
		CHECK(!strcmp(map_names(3), "b30 "), "a saved Glassed's maps: %s", map_names(3));
		CHECK(!strcmp(map_names(4), "bloodgulch chillout "), "a saved Slayer's maps: %s", map_names(4));
		CHECK(!strcmp(map_names(NONE), "bloodgulch chillout "), "the game's own maps: %s", map_names(NONE));
		ui_widget_port_gametype_choose(PICK(GLASSED));
		CHECK(!strcmp(map_names(NONE), "b30 "), "a Glassed game's own maps: %s", map_names(NONE));
		island_here = FALSE;
		now += HOST_GAME_LISTS_INTERVAL;
		CHECK(!map_names(2)[0], "no island, and Glassed's maps: %s", map_names(2));
		/* (off: the lists as they were) */
		glassed_on = FALSE;
		now += HOST_GAME_LISTS_INTERVAL;
		count = network_host_game_gametypes(&gametypes);
		CHECK(count == 4 && !strcmp(gametypes[2].name, "saved=ours"), "off, %d gametypes", count);
		CHECK(!strcmp(map_names(2), "bloodgulch chillout "), "off, a saved gametype's maps: %s", map_names(2));
		/* (Duel after Glassed, on every map; and in its place with Glassed
		off, on every map still) */
		glassed_on = duel_on = island_here = TRUE;
		now += HOST_GAME_LISTS_INTERVAL;
		count = network_host_game_gametypes(&gametypes);
		CHECK(count == 6 && !strcmp(gametypes[2].name, "glassed") && !strcmp(gametypes[3].name, "duel"),
			"Duel on, %d gametypes, the fourth %s", count, gametypes[3].name);
		CHECK(!strcmp(map_names(2), "b30 "), "Duel on, Glassed's maps: %s", map_names(2));
		CHECK(!strcmp(map_names(3), "bloodgulch chillout "), "Duel's maps: %s", map_names(3));
		CHECK(!strcmp(map_names(4), "b30 "), "Duel on, a saved Glassed's maps: %s", map_names(4));
		glassed_on = FALSE;
		now += HOST_GAME_LISTS_INTERVAL;
		count = network_host_game_gametypes(&gametypes);
		CHECK(count == 5 && !strcmp(gametypes[2].name, "duel"), "Duel alone, %d gametypes", count);
		CHECK(!strcmp(map_names(2), "bloodgulch chillout "), "Duel in Glassed's place, its maps: %s", map_names(2));
		return 0;
	}
	CASE("playlist")
	{
		struct server_rotation const *playlist;

		/* a host's playlist, read again as game.glassed changes */
		host(1);
		snprintf(playlist_text, sizeof(playlist_text), "b30:glassed,chillout:ctf,chillout:glassed,b30:duel");
		glassed_on = FALSE;
		playlist = network_host_game_playlist();
		CHECK(playlist->count == 4 && playlist->entries[0].rejected[0], "Glassed off and played");
		glassed_on = TRUE;
		playlist = network_host_game_playlist();
		CHECK(!playlist->entries[0].rejected[0], "Glassed on and refused: %s", playlist->entries[0].rejected);
		CHECK(!playlist->entries[1].rejected[0], "CTF refused: %s", playlist->entries[1].rejected);
		/* (and as game.duel does) */
		snprintf(playlist_text, sizeof(playlist_text), "chillout:duel,chillout:ctf");
		duel_on = FALSE;
		playlist = network_host_game_playlist();
		CHECK(strstr(playlist->entries[0].rejected, "game.duel") && !playlist->entries[1].rejected[0], "Duel off and played");
		duel_on = TRUE;
		playlist = network_host_game_playlist();
		CHECK(!playlist->entries[0].rejected[0], "Duel on and refused: %s", playlist->entries[0].rejected);
		snprintf(playlist_text, sizeof(playlist_text), "b30:glassed,chillout:ctf,chillout:glassed,b30:duel");
		playlist = network_host_game_playlist();
		CHECK(playlist->entries[2].rejected[0] && playlist->entries[3].rejected[0], "Glassed or Duel on the wrong map");
		CHECK(network_host_game_lobby_take(FALSE) && glassed_island_hosting(), "the playlist's Glassed not taken");
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), "the playlist's Glassed on %s", lobby_map());
		play();
		lobby_again();
		CHECK(network_host_game_lobby_take(FALSE) && !strcmp(lobby_map(), CHILL_OUT), "after it: %s", lobby_map());
		play();
		lobby_again();
		CHECK(network_host_game_lobby_take(FALSE) && glassed_island_hosting(), "the two refused not passed over");
		return 0;
	}
	CASE("no-island")
	{
		host(1);
		island_here = FALSE;
		ui_widget_port_gametype_choose(PICK(SLAYER));
		CHECK(!ui_widget_port_gametype_choose(PICK(GLASSED)), "Glassed picked without its map");
		CHECK(messages == 1, "said %ld times", messages);
		CHECK_MAP(BLOOD_GULCH, "the map changed to %s", lobby_map());
		CHECK(test_server.game.variant_options.mode == _game_mode_none, "the gametype changed");
		CHECK(ui_widget_port_gametype_choose(PICK(CTF)), "another gametype refused");
		CHECK_MAP(BLOOD_GULCH, "CTF on %s", lobby_map());
		/* (a build that does not play with others, as every map's) */
		island_here = TRUE;
		build_plays = FALSE;
		splitscreen = TRUE;
		CHECK(ui_widget_port_gametype_choose(PICK(GLASSED)), "refused on one machine");
		splitscreen = FALSE;
		ui_widget_port_gametype_choose(PICK(CTF));
		CHECK(!ui_widget_port_gametype_choose(PICK(GLASSED)) && unavailable == 1, "a build's map played with others");
		return 0;
	}
	CASE("setup")
	{
		/* Server Setup's edited gametype: Glassed on teams is no Glassed */
		struct game_variant variant = gametypes[GLASSED].variant;
		struct game_variant_options options = gametypes[GLASSED].options;

		host(1);
		ui_widget_port_gametype_choose(PICK(GLASSED));
		CHECK(ui_widget_port_game_variant_set(&variant, &options), "refused");
		CHECK_ISLAND(BLOOD_GULCH, "Glassed on %s", lobby_map());
		variant.universal_variant.teams = TRUE;
		CHECK(ui_widget_port_game_variant_set(&variant, &options), "refused");
		CHECK_MAP(BLOOD_GULCH, "Team Slayer on %s", lobby_map());
		variant.universal_variant.teams = FALSE;
		ui_widget_port_game_variant_set(&variant, &options);
		CHECK_ISLAND(BLOOD_GULCH, "Glassed on %s", lobby_map());
		return 0;
	}
	CASE("setting-changed")
	{
		/* (a Legacy game plays the gametype as Slayer: never on the island) */
		host(1);
		ui_widget_port_gametype_choose(PICK(GLASSED));
		standard = FALSE;
		glassed_island_update();
		CHECK_MAP(BLOOD_GULCH, "a Legacy game on %s", lobby_map());
		standard = TRUE;
		glassed_island_update();
		CHECK_ISLAND(BLOOD_GULCH, "Glassed on %s", lobby_map());
		/* (the game begun: left alone) */
		standard = FALSE;
		test_server.playing = TRUE;
		glassed_island_update();
		test_server.playing = FALSE;
		test_server.start_sent = TRUE;
		glassed_island_update();
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), "a started game's map changed");
		/* (turned on with no island here: Slayer stays) */
		test_server.start_sent = FALSE;
		glassed_island_update();
		standard = TRUE;
		island_here = FALSE;
		glassed_island_update();
		glassed_island_update();
		CHECK_MAP(BLOOD_GULCH, "no island, and on %s", lobby_map());
		CHECK(test_server.game.variant_options.mode == _game_mode_none && messages == 1, "said %ld times", messages);
		return 0;
	}
	CASE("test-setting")
	{
		/* debug.network_test: the map and gametype set as it sets them, the
		choosers not asked, so nothing is put right */
		host(1);
		ui_widget_port_gametype_choose(PICK(GLASSED));
		new_server();
		player_ui_set_game_variant(&gametypes[GLASSED].variant);
		player_ui_set_game_variant_options(&gametypes[GLASSED].options);
		network_game_server_change_game_variant(&test_server, &gametypes[GLASSED].variant);
		network_game_server_change_map_name(&test_server, BLOOD_GULCH);
		glassed_island_update();
		CHECK(!strcmp(lobby_map(), BLOOD_GULCH), "the test's map changed to %s", lobby_map());
		network_game_server_change_map_name(&test_server, GLASSED_ISLAND_LEVEL);
		player_ui_set_game_variant(&gametypes[SLAYER].variant);
		network_game_server_change_game_variant(&test_server, &gametypes[SLAYER].variant);
		glassed_island_update();
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), "the test's map changed to %s", lobby_map());
		return 0;
	}
	CASE("rotation")
	{
#define CHECK_PLAYS(text) CHECK(!entry_refused(text)[0], "%s refused: %s", text, entry_refused(text))
#define CHECK_REFUSED(text, why) CHECK(strstr(entry_refused(text), why), "%s not refused: \"%s\"", text, entry_refused(text))
		CHECK_PLAYS("b30:glassed");
		CHECK_PLAYS("b30:saved=ours");
		CHECK_PLAYS("b30:coop");
		CHECK_PLAYS("a30:coop");
		CHECK_PLAYS("bloodgulch");
		CHECK_PLAYS("bloodgulch:ctf");
		CHECK_PLAYS("custom_maps\\hugeass:ctf");
		CHECK_REFUSED("bloodgulch:glassed", "only on The Silent Cartographer");
		CHECK_REFUSED("bloodgulch:saved=ours", "only on The Silent Cartographer");
		CHECK_REFUSED("b30", "b30 is a campaign level (as co-op: b30:coop)");
		CHECK_REFUSED("b30:royale", "campaign level");
		/* (the two that halt the game) */
		CHECK_REFUSED("b30:duel", "campaign level");
		CHECK_REFUSED("chillout:glassed", "only on The Silent Cartographer");
		CHECK_PLAYS("chillout:duel");
		CHECK_REFUSED("b30:glassed_teams", "campaign level");
		CHECK_REFUSED("a30:glassed", "a30 is a campaign level");
		CHECK_REFUSED("custom_maps\\b30:glassed", "campaign level");
		CHECK_REFUSED("bloodgulch:coop", "not a campaign level");
		glassed_on = FALSE;
		CHECK_REFUSED("b30:glassed", "game.glassed");
		CHECK_REFUSED("bloodgulch:glassed", "game.glassed");
		/* (a dedicated server reads the setting once, as it starts: told to
		start again; a player's own game is not) */
		CHECK(!strstr(entry_refused("b30:glassed"), "restart"), "a player told to restart a server: %s",
			entry_refused("b30:glassed"));
		server_mode = TRUE;
		CHECK_REFUSED("b30:glassed", "then restart the server");
		server_mode = FALSE;
		glassed_on = TRUE;
		standard = FALSE;
		server_mode = TRUE;
		CHECK_REFUSED("b30:glassed", "Legacy");
		CHECK_PLAYS("bloodgulch:ctf");
		CHECK_REFUSED("chillout:duel", "Duel is not a Legacy game's");
		CHECK_PLAYS("chillout:royale");
		standard = TRUE;
		CHECK_PLAYS("chillout:duel");
		/* (Duel off: said, on a server how to start it again) */
		duel_on = FALSE;
		CHECK_REFUSED("chillout:duel", "then restart the server");
		CHECK_PLAYS("chillout:duel_teams");
		server_mode = FALSE;
		CHECK_REFUSED("chillout:duel", "game.duel = true turns it on");
		CHECK_REFUSED("b30:duel", "campaign level");
		CHECK_PLAYS("chillout:ctf");
		CHECK_PLAYS("b30:glassed");
		duel_on = TRUE;
		island_here = FALSE;
		CHECK_REFUSED("b30:glassed", "no map b30");
		return 0;
	}
	CASE("host-map")
	{
		char reason[160] = "";

		host(2);
		snprintf(last_used_map, sizeof(last_used_map), "%s", BLOOD_GULCH);
		ui_widget_port_gametype_choose(PICK(SLAYER));
		CHECK(!network_host_game_change("b30", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(reason, "campaign level"), "Slayer kept on the island: %s", reason);
		CHECK(!network_host_game_change("b30:duel", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(reason, "campaign level"), "Duel on the island: %s", reason);
		CHECK_MAP(CHILL_OUT, "a refusal changed the map to %s", lobby_map());
		duel_on = FALSE;
		CHECK(!network_host_game_change("bloodgulch:duel", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(reason, "game.duel"), "Duel off: %s", reason);
		CHECK_MAP(CHILL_OUT, "a refusal changed the map to %s", lobby_map());
		duel_on = TRUE;
		CHECK(!network_host_game_change("bloodgulch:glassed", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(reason, "only on The Silent Cartographer"), "Glassed elsewhere: %s", reason);
		CHECK(network_host_game_change("b30:glassed", _host_game_now, NONE, reason, sizeof(reason)), "refused: %s", reason);
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL) && glassed_island_hosting(), "Glassed on %s", lobby_map());
		/* (a map alone, the gametype kept: the island alone) */
		CHECK(!network_host_game_change("bloodgulch", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(reason, "only on The Silent Cartographer"), "Glassed kept elsewhere: %s", reason);
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL), "a refusal changed the map to %s", lobby_map());
		test_server.game.variant_options.glassed_squad = 1;
		CHECK(network_host_game_change("b30", _host_game_now, NONE, reason, sizeof(reason)), "b30 alone refused: %s",
			reason);
		CHECK(glassed_island_hosting() && test_server.game.variant_options.glassed_squad == 1, "the solos not kept");
		/* (the menus' next gametype: the map before it) */
		ui_widget_port_gametype_choose(PICK(CTF));
		CHECK(!strcmp(lobby_map(), CHILL_OUT), "CTF after it on %s", lobby_map());
		CHECK(network_host_game_change("bloodgulch:ctf", _host_game_now, NONE, reason, sizeof(reason)), "refused: %s",
			reason);
		CHECK(!strcmp(lobby_map(), BLOOD_GULCH), "CTF on %s", lobby_map());
		return 0;
	}
	CASE("host-map-first")
	{
		/* (host_map's Glassed on a new server, no gametype picked in the PC
		menus first (the Xbox menus, a matchmaking host, the console): a map
		picked after it waits for the next gametype, and a Legacy game is
		put right, as after a pick) */
		char reason[160] = "";

		host(1);
		CHECK(network_host_game_change("b30:glassed", _host_game_now, NONE, reason, sizeof(reason)), "refused: %s", reason);
		CHECK(!strcmp(lobby_map(), GLASSED_ISLAND_LEVEL) && glassed_island_hosting(), "Glassed on %s", lobby_map());
		CHECK(ui_widget_port_multiplayer_map_choose(2), "the map refused");
		CHECK_ISLAND(CHILL_OUT, "a map picked after host_map's Glassed took it to %s", lobby_map());
		standard = FALSE;
		glassed_island_update();
		CHECK_MAP(CHILL_OUT, "a Legacy game after host_map's Glassed on %s", lobby_map());
		standard = TRUE;
		return 0;
	}
	CASE("host-map-legacy")
	{
		char reason[160] = "";

		host(1);
		ui_widget_port_gametype_choose(PICK(CTF));
		standard = FALSE;
		CHECK(!network_host_game_change("b30:glassed", _host_game_now, NONE, reason, sizeof(reason)),
			"a Legacy game on the island");
		CHECK(strstr(logged, "Legacy"), "why not said: %s", logged);
		CHECK_MAP(BLOOD_GULCH, "the map changed to %s", lobby_map());
		/* (in a game: said at once, and the game goes on) */
		test_server.playing = TRUE;
		CHECK(!network_host_game_change("b30:glassed", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(reason, "Legacy"), "a Legacy game ended for Glassed: %s", reason);
		CHECK(!host_game.has_next, "Glassed waits for a Legacy game's end");
		CHECK(!network_host_game_change("chillout:duel", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(reason, "Duel is not played in a Legacy game") && !host_game.has_next, "a Legacy game ended for Duel: %s",
			reason);
		/* (Duel in the lobby, by its name; the lobby's own map and gametype
		stay, and a map alone is changed whatever the gametype) */
		test_server.playing = FALSE;
		logged[0] = 0;
		CHECK(!network_host_game_change("chillout:duel", _host_game_now, NONE, reason, sizeof(reason)) &&
			strstr(logged, "Duel is not played in a Legacy game"), "Duel in a Legacy lobby: %s", logged);
		CHECK_MAP(BLOOD_GULCH, "a refused Duel changed the map to %s", lobby_map());
		CHECK(network_host_game_change("chillout:duel_teams", _host_game_now, NONE, reason, sizeof(reason)),
			"Duel on teams refused: %s", reason);
		CHECK(network_host_game_change("chillout", _host_game_now, NONE, reason, sizeof(reason)), "a map alone refused: %s",
			reason);
		test_server.playing = TRUE;
		CHECK(network_host_game_change("chillout:ctf", _host_game_after, NONE, reason, sizeof(reason)), "refused: %s", reason);
		standard = TRUE;
		CHECK(network_host_game_change("b30:glassed", _host_game_after, NONE, reason, sizeof(reason)) && host_game.has_next,
			"refused in an OpenH1 game: %s", reason);
		CHECK(network_host_game_change("chillout:duel", _host_game_after, NONE, reason, sizeof(reason)) && host_game.has_next,
			"Duel refused in an OpenH1 game: %s", reason);
		return 0;
	}
	CASE("lobby-words")
	{
		CHECK_WORDS(limits(game_of(GLASSED, 0, 15, 10)), L"Twos", "Glassed's limits");
		CHECK_WORDS(limits(game_of(GLASSED, 1, 15, 0)), L"Solos", "solos' limits");
		CHECK_WORDS(description(game_of(GLASSED, 0, 15, 0)),
			L"Find weapons, outrun the fire, be the last squad alive.", "Glassed's words");
		CHECK_WORDS(description(game_of(GLASSED, 1, 15, 0)),
			L"Find weapons, outrun the fire, be the last player alive.", "solos' words");
		CHECK_WORDS(limits(game_of(DUEL, 0, 3, 0)), L"First to 3 rounds", "Duel's limits");
		CHECK_WORDS(limits(game_of(DUEL, 0, 1, 0)), L"First to 1 round", "Duel's limits");
		/* (the others' as they were) */
		CHECK_WORDS(limits(game_of(SLAYER, 0, 15, 0)), L"15 kills", "Slayer's limits");
		CHECK_WORDS(limits(game_of(SLAYER, 0, 15, 10)), L"15 kills \x00B7 10 min", "Slayer's limits");
		CHECK_WORDS(limits(game_of(ROYALE, 0, 15, 0)), L"15 kills", "Royale's limits");
		CHECK_WORDS(limits(game_of(CTF, 0, 3, 0)), L"3 captures", "CTF's limits");
		CHECK_WORDS(description(game_of(SLAYER, 0, 15, 0)), L"Kill every other player. The most kills wins.",
			"Slayer's words");
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
