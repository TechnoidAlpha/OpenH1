/*
GAMETYPE_EDITOR_KEEP_HOST.C (test)

The new host screens keep what the gametype editor keeps
(gametype_editor_keep.c): Host Server Setup's rows (host_server_setup_menu.inc's
host_setup_rows_build, host_setup_cell and host_setup_step_row) on a Glassed
or Duel gametype show its mode's name and leave it as it is, an offered mode
still steps, and Glassed's rules tab has its SQUADS, GULAG, VEHICLES and
COVENANT rows; the server tab's MAP row shows Glassed's island and stays on it
(host_setup_map_kept), and is another gametype's to step and to browse; Host
Gametype Select's detail (host_gametype_select_menu.inc's
pc_menu_host_gt_value) says Glassed's squads. test_gametype_editor_keep_host.py
takes the code (under_test_types.inc, under_test.inc).
*/

#include <stddef.h>
#include <wchar.h>

#include "harness.h"

#ifndef _WIN32
#include <strings.h>
#define _stricmp strcasecmp
#endif

typedef unsigned short word;
#define PIN(x, low, high) ((x) < (low) ? (low) : (x) > (high) ? (high) : (x))
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define NUMBEROF(array) ((int)(sizeof(array) / sizeof((array)[0])))
#define csmemcpy memcpy
#define csmemset memset

#include "under_test_types.inc"

/* ---------- the gametype being edited (only what the rows read) */

struct game_variant
{
	wchar_t human_readable_game_description[12];
	long game_engine_index;
	union
	{
		struct { byte kills_score; } ctf;
		byte bytes[8];
	} game_engine_variant;
	struct
	{
		boolean teams;
		long vehicle_set;
		unsigned long flags;
		real health;
		long score_to_win;
	} universal_variant;
};

struct game_variant_options
{
	byte radar_players;
	byte vehicle_set[2];
	byte vehicle_counts[2][NUMBER_OF_VARIANT_VEHICLES];
	byte loadout;
	byte mode;
	byte hardcore;
	byte royale_bleed_out;
	byte royale_revive;
	byte royale_gulag;
	byte glassed_squad;
	byte glassed_left_out;
};

#define OPTIONS_FIELD(field) (short)offsetof(struct game_variant_options, field)
#define VARIANT_FIELD(field) (short)offsetof(struct game_variant, field)

static struct game_variant test_variant;
static struct game_variant_options test_options;
static boolean royale_on;
static boolean cooperative;
static int sounds;

static struct game_variant *edit_variant(void) { return &test_variant; }
static struct game_variant_options *edit_options(void) { return &test_options; }
#define royale_enabled() (royale_on)

/* ---------- the rest of the screens' world, stubbed */

struct widget_instance;
struct event_record;

#define MENU_TABLE_TEXT_LENGTH 64
struct menu_table_cell
{
	unsigned short text[MENU_TABLE_TEXT_LENGTH];
	short opens;
	boolean editing;
};

static void halo_menus_utf16(char const *text, unsigned short *words, short size)
{
	short i;

	for (i = 0; text[i] && i < size - 1; i++)
		words[i] = (unsigned char)text[i];
	words[i] = 0;
}

struct pc_menu_setting
{
	char const *setting;
	char const *values[4];
	short value_count;
};

static boolean host_setup_setting_info(char const *spinner, struct pc_menu_setting *out_setting,
	char const **out_shown, short *out_index)
{
	return FALSE;
}

#define TEXT_FIELD_LENGTH 64
static struct
{
	wchar_t game_name[32];
	char game_password[PASSWORD_LENGTH + 1];
	short mode;
	short last_host_mode;
	short bank_count;
} multiplayer;

#define KEYBOARD_FIELD 1
struct keyboard_request
{
	short kind;
	short local_player;
	short controller;
	wchar_t *text;
	short maximum;
	wchar_t const *title;
	wchar_t const *caption;
	boolean masked;
	void (*closed)(void);
};
static void server_password_keyboard_closed(void) {}
static wchar_t server_password_keyboard_text[PASSWORD_LENGTH + 1];
static struct { wchar_t text[32]; boolean up; } server_name_keyboard;
static struct { boolean enter_ends; } text_field;

static short maximum_players[] = { 16 };
static short server_settings_maximum_players_index_value;
static short *server_settings_maximum_players_index(void) { return &server_settings_maximum_players_index_value; }
static short const server_settings_game_modes[4];

#define SOUND_CURSOR 0
#define SOUND_FORWARD 1
#define ui_play_audio_feedback_sound(sound) (sounds++)
#define platform_log(...) ((void)0)
#define setting_write(setting, value) TRUE
#define text_field_editing(field) FALSE
#define text_field_end(keep) ((void)0)
#define text_field_begin(widget, text, length, done) ((void)0)
#define text_field_begin_masked(widget, text, length, done) ((void)0)
#define halo_keyboard_prompts() FALSE
#define ui_widget_port_touch_menus() FALSE
#define keyboard_active() FALSE
#define keyboard_new() FALSE
#define keyboard_open(request) FALSE
#define keyboard_field_launch(text, size, title, caption) FALSE
#define wide_to_text(wide, text, size) ((text)[0] = 0)
#define invite_copy() FALSE
#define p2p_invite_link(text, size) FALSE
#define p2p_set_hosting_public(public) ((void)0)
#define config_boolean(name) FALSE
#define config_string(name) ""
#define hosting_cooperative() (cooperative)
#define server_settings_local_game() TRUE
#define server_settings_internet_host() FALSE
#define server_settings_private() FALSE
#define server_settings_private_set(private) ((void)0)
#define server_settings_game_mode() 0
#define server_settings_game_mode_set(mode) ((void)0)
#define host_setup_has_remote_players() FALSE
#define network_game_accept_remote_connections(accept) ((void)0)
#define p2p_set_hosting_allowed(allowed) ((void)0)
#define gametype_setup_begin() ((void)0)
#define gametype_setup_end() ((void)0)

/* (Host gametype select's: the chosen gametype is test_variant and
test_options; game_modes_variant_mode as game_modes.c has it, its settings
on) */
#define GAMETYPE_BANK_STANDARD 0
#define ROW_TEXT_LENGTH 64
#define _gametype_picture_unknown 0
static struct
{
	short search_matches;
	char search[32];
	short bank;
	short chosen;
	boolean picker;
	boolean picker_from_lobby;
} host_gt;
#define host_gt_searching() FALSE
#define host_gt_tab_id(bank) "goath1"
#define host_gt_has_custom() FALSE
#define host_gt_profile_at(chosen, bank) 0L
#define host_gt_bank_heading(bank) "GOAT H1"
#define gametype_picture_frame(engine) 0
#define gametype_display_name(profile, wide) ((wide)[0] = 0)
#define gametype_rules_text(profile, wide, size) ((wide)[0] = 0)
static void host_map_wide_to_utf8(wchar_t const *wide, char *text, unsigned long size, boolean lines)
{
	unsigned long i;

	for (i = 0; wide[i] && i + 1 < size; i++)
		text[i] = (char)wide[i];
	text[i] = 0;
}

/* (the lobby's name of a map: the level's file here, but the island's) */
#define GLASSED_ISLAND_LEVEL "levels\\b30\\b30"
static void lobby_board_map_text(char const *level, wchar_t *text, short size)
{
	wcscpy(text, !strcmp(level, GLASSED_ISLAND_LEVEL) ? L"The Silent Cartographer" : L"?");
}

/* (the hosted game's map, the maps the MAP row steps through, and what its
presses did: the map chosen, NONE for none, and the screen opened) */
struct network_game
{
	struct { char name[64]; } map;
};

static struct network_game hosted_game;
/* (glassed_island.c's: the lobby's game is Glassed) */
static boolean hosted_glassed;
#define glassed_island_hosting() (hosted_glassed)
static struct { boolean picker; boolean picker_from_lobby; } host_map;
static char const *const multiplayer_maps[] =
{
	"levels\\test\\a", "levels\\test\\b", "levels\\test\\c", "levels\\test\\d"
};
static short map_chosen;
static int screens_opened;
static char const *screen_opened;

static void *global_network_game_server_get(void) { return &hosted_game; }
static struct network_game *network_game_server_get_game(void *server) { return server; }

static short ui_widget_port_multiplayer_maps(char const *const **names, short *last_used)
{
	*names = multiplayer_maps;
	*last_used = 0;
	return NUMBEROF(multiplayer_maps);
}

static boolean ui_widget_port_multiplayer_map_choose(short level_index)
{
	map_chosen = level_index;
	return TRUE;
}

static boolean menu_tags_open(struct widget_instance *widget, struct event_record *event, char const *screen,
	boolean *deleted)
{
	screens_opened++;
	screen_opened = screen;
	*deleted = TRUE;
	return TRUE;
}

static boolean campaign_fail(void) { return FALSE; }

/* (the gametype editor's OK, gametype_options_save: the screen saved has MODE
or not, and its spinners, TEAM PLAY's left at YES) */
static boolean screen_has_mode;
#define gametype_options_list(widget) ((struct widget_instance *)&test_variant)
#define named(list, name, index) (!strcmp(name, "oce_mode_spinner") && screen_has_mode)
#define vehicles_keep(list) ((void)0)
#define gametype_options_each(list, save) (test_variant.universal_variant.teams = TRUE)

/* (the GAMETYPE row's list: none to step to here) */
#define MAXIMUM_GAMETYPES 100
#define ustrcmp wcscmp
static short ui_widget_port_gametypes(long *indices, short maximum, short *last_used) { return 0; }
static boolean ui_widget_port_gametype_choose(long profile_index) { return FALSE; }

#define game_variant_options_default(variant, options) ((void)0)

static boolean playlist_profile_get(long profile, struct game_variant *variant)
{
	*variant = test_variant;
	return TRUE;
}

static boolean playlist_profile_get_options(long profile, struct game_variant_options *options)
{
	*options = test_options;
	return TRUE;
}

static short game_modes_variant_mode(struct game_variant const *variant, struct game_variant_options const *options)
{
	if (variant->game_engine_index != game_engine_slayer)
		return _game_mode_none;
	switch (options->mode)
	{
	case _game_mode_infection:
		return variant->universal_variant.teams ? _game_mode_infection : _game_mode_none;
	case _game_mode_gun_game:
	case _game_mode_royale:
	case _game_mode_glassed:
	case _game_mode_duel:
		return !variant->universal_variant.teams ? options->mode : _game_mode_none;
	}
	return options->mode == _game_mode_swat ? _game_mode_swat : _game_mode_none;
}

#include "under_test.inc"

/* ---------- the cases */

/* a free for all Slayer gametype of a mode, as game_modes.c builds them */
static void gametype(short mode, byte squad)
{
	memset(&test_variant, 0, sizeof(test_variant));
	memset(&test_options, 0, sizeof(test_options));
	test_variant.game_engine_index = game_engine_slayer;
	test_options.mode = (byte)mode;
	test_options.royale_bleed_out = 30;
	test_options.royale_revive = 3;
	test_options.royale_gulag = TRUE;
	test_options.glassed_squad = squad;
	host_setup.tab = HOST_SETUP_TAB_RULES;
	host_setup_rows_build();
}

/* the rules tab's row of that label, NONE without one */
static short row_labelled(char const *label)
{
	short index;

	for (index = 0; index < host_setup.row_count; index++)
	{
		if (host_setup.rows[index].kind != HOST_SETUP_ROW_HEADING && !strcmp(host_setup.rows[index].label, label))
			return index;
	}
	return NONE;
}

/* a row pressed: left (-1), right (1) or A (activate) */
static boolean step_row(short index, short delta, boolean activate)
{
	boolean widget_deleted = FALSE;

	return host_setup_step_row(NULL, NULL, index, delta, activate, &widget_deleted);
}

/* a row's value as the screen shows it */
static char const *value_of(short index)
{
	static char text[MENU_TABLE_TEXT_LENGTH];
	struct menu_table_cell cell;
	short i;

	memset(&cell, 0, sizeof(cell));
	host_setup_cell(index, "value", FALSE, &cell);
	for (i = 0; cell.text[i] && i < MENU_TABLE_TEXT_LENGTH - 1; i++)
		text[i] = (char)cell.text[i];
	text[i] = 0;
	return text;
}

/* the select screen's detail line */
static char const *meta(void)
{
	static char value[96];

	value[0] = 0;
	pc_menu_host_gt_value("host_gt.panel.meta", value, sizeof(value));
	return value;
}

/* what a row's place is marked as opening */
static short opens_of(short index)
{
	struct menu_table_cell cell;

	memset(&cell, 0, sizeof(cell));
	host_setup_cell(index, "value", FALSE, &cell);
	return cell.opens;
}

/* a kept mode's row on the rules tab: shown by name, with no arrows; left,
right and A leave it */
static void check_kept(short mode, char const *name)
{
	short pass;

	for (pass = 0; pass < 2; pass++)
	{
		short row;

		royale_on = pass == 0;
		gametype(mode, 0);
		row = row_labelled("SPECIAL MODE");
		CHECK(row != NONE, "no SPECIAL MODE row");
		CHECK(!strcmp(value_of(row), name), "%s shown as %s (game.royale %s)", name, value_of(row),
			royale_on ? "on" : "off");
		CHECK(opens_of(row) == MENU_TABLE_OPENS_PLAIN, "%s's SPECIAL MODE drawn with arrows", name);
		step_row(row, -1, FALSE);
		CHECK(test_options.mode == mode, "left set %s's mode to %d", name, test_options.mode);
		step_row(row, 1, FALSE);
		CHECK(test_options.mode == mode, "right set %s's mode to %d", name, test_options.mode);
		step_row(row, 1, TRUE);
		CHECK(test_options.mode == mode, "A set %s's mode to %d", name, test_options.mode);
		CHECK(!test_variant.universal_variant.teams, "%s made a team game", name);
		CHECK(!strcmp(value_of(row), name), "%s shown as %s after the presses", name, value_of(row));
	}
}

/* the server tab of the gametype as it is, its game on that map: its MAP row */
static short server_map_row(char const *level)
{
	short row;

	snprintf(hosted_game.map.name, sizeof(hosted_game.map.name), "%s", level);
	map_chosen = NONE;
	screens_opened = 0;
	screen_opened = "";
	host_map.picker = FALSE;
	host_setup.returning_from_picker = FALSE;
	host_setup.return_row_kind = NONE;
	host_setup.tab = HOST_SETUP_TAB_SERVER;
	host_setup_rows_build();
	row = row_labelled("MAP");
	CHECK(row != NONE && host_setup.rows[row].kind == HOST_SETUP_ROW_MAP, "no MAP row on the server tab");
	return row;
}

/* a gametype's MAP row with the map its host's to choose: left and right step
it, and A opens the list */
static void check_map_free(char const *name)
{
	short map = server_map_row(multiplayer_maps[1]);

	CHECK(!strcmp(host_setup.rows[map].help, "The map to play. Press Enter or A to browse all maps (Stock, Custom, MCC, "
		"Co-op), or Left/Right to cycle."), "%s's MAP row says: %s", name, host_setup.rows[map].help);
	CHECK(opens_of(map) == MENU_TABLE_OPENS_LIST, "%s's MAP row not marked as a list", name);
	CHECK(step_row(map, 1, FALSE) && map_chosen == 2, "right on %s's MAP row chose %d", name, map_chosen);
	CHECK(step_row(map, -1, FALSE) && map_chosen == 0, "left on %s's MAP row chose %d", name, map_chosen);
	CHECK(!screens_opened, "%s's MAP row opened %s for a step", name, screen_opened);
	map_chosen = NONE;
	CHECK(step_row(map, 1, TRUE) && screens_opened == 1 && !strcmp(screen_opened, HOST_SETUP_MAP_SCREEN),
		"A on %s's MAP row opened %s", name, screen_opened);
	CHECK(host_map.picker && host_setup.returning_from_picker && host_setup.return_row_kind == HOST_SETUP_ROW_MAP,
		"%s's map list does not come back to the MAP row", name);
	CHECK(map_chosen == NONE, "A on %s's MAP row chose %d", name, map_chosen);
}

int main(int argc, char **argv)
{
	const char *case_name = argc > 1 ? argv[1] : "";

	CASE("glassed-mode")
	{
		check_kept(_game_mode_glassed, "GLASSED");
		return 0;
	}
	CASE("duel-mode")
	{
		check_kept(_game_mode_duel, "DUEL");
		/* (Duel has no rows of its own: the editor's screen has none) */
		CHECK(row_labelled("SQUADS") == NONE && row_labelled("GULAG") == NONE && row_labelled("BLEED OUT") == NONE,
			"Duel given another mode's rows");
		return 0;
	}
	CASE("glassed-rows")
	{
		short squads, gulag;

		royale_on = FALSE;
		gametype(_game_mode_glassed, 0);
		squads = row_labelled("SQUADS");
		gulag = row_labelled("GULAG");
		CHECK(squads != NONE && gulag != NONE, "Glassed's rules tab without SQUADS or GULAG");
		CHECK(squads == row_labelled("HARDCORE") + 1 && gulag == squads + 1, "Glassed's rows not below HARDCORE");
		CHECK(row_labelled("BLEED OUT") == NONE && row_labelled("REVIVE TIME") == NONE,
			"Glassed given Royale's downs, which it has none of");
		CHECK(!strcmp(value_of(squads), "SQUADS OF TWO"), "squads of two shown as %s", value_of(squads));
		step_row(squads, 1, FALSE);
		CHECK(test_options.glassed_squad == 1, "right did not make solos (%d)", test_options.glassed_squad);
		CHECK(!strcmp(value_of(squads), "SOLOS"), "solos shown as %s", value_of(squads));
		step_row(squads, -1, FALSE);
		CHECK(test_options.glassed_squad == 0, "left did not make squads of two (%d)", test_options.glassed_squad);
		CHECK(!strcmp(value_of(gulag), "ON"), "the gulag shown as %s", value_of(gulag));
		step_row(gulag, 1, FALSE);
		CHECK(!test_options.royale_gulag && !strcmp(value_of(gulag), "OFF"), "the gulag not turned off");
		CHECK(test_options.mode == _game_mode_glassed, "Glassed's rows changed its mode");
		return 0;
	}
	/* Glassed's VEHICLES row, below GULAG: ON on the byte's 0 (an older
	gametype's), a press turns it OFF (1) and another ON again */
	CASE("glassed-vehicles")
	{
		short vehicles;

		royale_on = FALSE;
		gametype(_game_mode_glassed, 0);
		vehicles = row_labelled("VEHICLES");
		CHECK(vehicles != NONE, "Glassed's rules tab without VEHICLES");
		CHECK(vehicles == row_labelled("GULAG") + 1, "VEHICLES not below GULAG");
		CHECK(!strcmp(value_of(vehicles), "ON"), "vehicles on shown as %s", value_of(vehicles));
		step_row(vehicles, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_vehicles_bit),
			"right did not turn vehicles off (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(vehicles), "OFF"), "vehicles off shown as %s", value_of(vehicles));
		step_row(vehicles, 1, FALSE);
		CHECK(test_options.glassed_left_out == 0, "right again did not turn vehicles on (%d)",
			test_options.glassed_left_out);
		CHECK(!strcmp(value_of(vehicles), "ON"), "vehicles on again shown as %s", value_of(vehicles));
		CHECK(test_options.mode == _game_mode_glassed && test_options.glassed_squad == 0 && test_options.royale_gulag,
			"the VEHICLES row changed another option");
		gametype(_game_mode_royale, 0);
		CHECK(row_labelled("VEHICLES") == NONE, "Royale given Glassed's VEHICLES row");
		return 0;
	}
	/* Glassed's COVENANT row, below VEHICLES: ON on its flag's 0, a press
	turns it OFF (its own flag alone, the vehicles' left as they are) and
	another ON again */
	CASE("glassed-covenant")
	{
		short covenant, vehicles;

		royale_on = FALSE;
		gametype(_game_mode_glassed, 0);
		covenant = row_labelled("COVENANT");
		vehicles = row_labelled("VEHICLES");
		CHECK(covenant != NONE, "Glassed's rules tab without COVENANT");
		CHECK(covenant == vehicles + 1, "COVENANT not below VEHICLES");
		CHECK(!strcmp(value_of(covenant), "ON"), "the Covenant on shown as %s", value_of(covenant));
		step_row(covenant, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_covenant_bit),
			"right did not turn the Covenant off alone (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(covenant), "OFF") && !strcmp(value_of(vehicles), "ON"),
			"the Covenant off shown as %s, the vehicles as %s", value_of(covenant), value_of(vehicles));
		step_row(vehicles, 1, FALSE);
		CHECK(test_options.glassed_left_out == (FLAG(_glassed_left_out_covenant_bit) |
			FLAG(_glassed_left_out_vehicles_bit)), "both off not both flags (%d)", test_options.glassed_left_out);
		step_row(covenant, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_vehicles_bit),
			"right again did not turn the Covenant on, the vehicles kept off (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(covenant), "ON"), "the Covenant on again shown as %s", value_of(covenant));
		CHECK(test_options.mode == _game_mode_glassed && test_options.glassed_squad == 0 && test_options.royale_gulag,
			"the COVENANT row changed another option");
		gametype(_game_mode_royale, 0);
		CHECK(row_labelled("COVENANT") == NONE, "Royale given Glassed's COVENANT row");
		return 0;
	}
	/* Glassed's MARINES row, below COVENANT: ON on its flag's 0, a press
	turns it OFF (its own flag alone, the Covenant's and the vehicles' left as
	they are) and another ON again */
	CASE("glassed-marines")
	{
		short marines, covenant;

		royale_on = FALSE;
		gametype(_game_mode_glassed, 0);
		marines = row_labelled("MARINES");
		covenant = row_labelled("COVENANT");
		CHECK(marines != NONE, "Glassed's rules tab without MARINES");
		CHECK(marines == covenant + 1, "MARINES not below COVENANT");
		CHECK(!strcmp(value_of(marines), "ON"), "the Marines on shown as %s", value_of(marines));
		step_row(marines, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_marines_bit),
			"right did not turn the Marines off alone (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(marines), "OFF") && !strcmp(value_of(covenant), "ON"),
			"the Marines off shown as %s, the Covenant as %s", value_of(marines), value_of(covenant));
		step_row(covenant, 1, FALSE);
		CHECK(test_options.glassed_left_out == (FLAG(_glassed_left_out_marines_bit) |
			FLAG(_glassed_left_out_covenant_bit)), "both off not both flags (%d)", test_options.glassed_left_out);
		step_row(marines, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_covenant_bit),
			"right again did not turn the Marines on, the Covenant kept off (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(marines), "ON"), "the Marines on again shown as %s", value_of(marines));
		CHECK(test_options.mode == _game_mode_glassed && test_options.glassed_squad == 0 && test_options.royale_gulag,
			"the MARINES row changed another option");
		gametype(_game_mode_royale, 0);
		CHECK(row_labelled("MARINES") == NONE, "Royale given Glassed's MARINES row");
		return 0;
	}
	/* Glassed's MAP row (the server tab's), its island and locked, another
	gametype's its host's; no score or time, which do not end Glassed; and
	Duel's score, which counts rounds */
	CASE("map-and-limits")
	{
		struct game_variant_options before;
		short map, mode;

		royale_on = FALSE;
		gametype(_game_mode_glassed, 0);
		hosted_glassed = TRUE;
		map = server_map_row(GLASSED_ISLAND_LEVEL);
		CHECK(map == 0 && row_labelled("GAMETYPE") == 1, "Glassed's MAP row at %d", map);
		CHECK(!strcmp(host_setup.rows[map].help, "Glassed is always played on The Silent Cartographer. Another gametype "
			"gets your own map back."), "Glassed's MAP row says: %s", host_setup.rows[map].help);
		CHECK(!strcmp(value_of(map), "The Silent Cartographer"), "the map shown as %s", value_of(map));
		/* (MENU_TABLE_OPENS_NONE has arrows) */
		CHECK(opens_of(map) == MENU_TABLE_OPENS_PLAIN, "Glassed's MAP row marked as a list, or drawn with arrows");
		before = test_options;
		sounds = 0;
		CHECK(!step_row(map, 1, FALSE) && !step_row(map, -1, FALSE) && map_chosen == NONE, "the MAP row stepped (to %d)",
			map_chosen);
		CHECK(!step_row(map, 1, TRUE) && !screens_opened && !host_map.picker && !host_setup.returning_from_picker,
			"A on the MAP row opened %s", screen_opened);
		CHECK(!sounds && !memcmp(&before, &test_options, sizeof(before)), "the MAP row changed an option");
		hosted_glassed = FALSE;
		gametype(_game_mode_glassed, 0);
		CHECK(row_labelled("MAP") == NONE, "a second MAP row on Glassed's rules tab");
		CHECK(row_labelled("KILLS TO WIN") == NONE && row_labelled("ROUNDS TO WIN") == NONE &&
			row_labelled("TIME LIMIT") == NONE, "Glassed given a score or time limit");
		CHECK(!strstr(host_setup.rows[row_labelled("SPECIAL MODE")].help, "SWAT"), "Glassed's SPECIAL MODE offers SWAT");
		CHECK(strstr(host_setup.rows[row_labelled("COVENANT")].help, "Hunters"), "COVENANT without its Hunters");
		CHECK(strstr(host_setup.rows[row_labelled("COVENANT")].help, "OFF takes them out too"), "COVENANT without its OFF");
		CHECK(strstr(host_setup.rows[row_labelled("GULAG")].help, "closes at the third surge"), "GULAG without its close");
		CHECK(strstr(host_setup.rows[row_labelled("SQUADS")].help, "more than 64 players play in twos"),
			"SQUADS without its big games");
		gametype(_game_mode_duel, 0);
		CHECK(row_labelled("ROUNDS TO WIN") != NONE && row_labelled("KILLS TO WIN") == NONE, "Duel's score not rounds");
		CHECK(row_labelled("TIME LIMIT") != NONE && row_labelled("MAP") == NONE, "Duel's rows not its own");
		check_map_free("Duel");
		/* (Glassed's mode on teams is Slayer) */
		gametype(_game_mode_glassed, 0);
		test_variant.universal_variant.teams = TRUE;
		host_setup_rows_build();
		CHECK(row_labelled("MAP") == NONE && row_labelled("KILLS TO WIN") != NONE, "Team Slayer's rows Glassed's");
		check_map_free("Team Slayer");
		for (mode = _game_mode_none; mode < NUMBER_OF_GAME_MODES; mode++)
		{
			if (mode == _game_mode_glassed || mode == _game_mode_duel)
				continue;
			gametype(mode, 0);
			CHECK(row_labelled("MAP") == NONE && row_labelled("KILLS TO WIN") != NONE && row_labelled("TIME LIMIT") != NONE,
				"mode %d's rows changed", mode);
			CHECK(strstr(host_setup.rows[row_labelled("SPECIAL MODE")].help, "SWAT"), "mode %d's SPECIAL MODE", mode);
			check_map_free("another mode");
		}
		/* (Royale's GULAG row as it was) */
		gametype(_game_mode_royale, 0);
		CHECK(!strcmp(host_setup.rows[row_labelled("GULAG")].help,
			"Give eliminated players a 1v1 second chance in the Gulag."), "Royale's GULAG row changed");
		/* (co-op, the gametype edited before it left as Glassed: its list opens,
		and its map does not step, as upstream has it) */
		gametype(_game_mode_glassed, 0);
		cooperative = TRUE;
		map = server_map_row(GLASSED_ISLAND_LEVEL);
		CHECK(opens_of(map) == MENU_TABLE_OPENS_LIST, "co-op's MAP row not marked as a list");
		CHECK(!step_row(map, 1, FALSE) && map_chosen == NONE, "co-op's MAP row stepped (to %d)", map_chosen);
		CHECK(step_row(map, 1, TRUE) && !strcmp(screen_opened, HOST_SETUP_MAP_SCREEN), "A on co-op's MAP row opened %s",
			screen_opened);
		cooperative = FALSE;
		return 0;
	}
	/* the MAP row before the rules are applied, the lobby's game and the copy
	set up not both Glassed: a map that will not be the lobby's is not shown as
	the host's to step, nor the host's as the island's */
	CASE("map-before-apply")
	{
		static struct { boolean lobby, copy; } const both[] = { { TRUE, TRUE }, { TRUE, FALSE }, { FALSE, TRUE } };
		short way, index, map;

		for (index = 0; index < NUMBEROF(both); index++)
		{
			/* (no longer Glassed by another engine, then by teams) */
			for (way = 0; way < 2; way++)
			{
				gametype(_game_mode_glassed, 0);
				if (!both[index].copy && way == 0)
					test_variant.game_engine_index = game_engine_ctf;
				else if (!both[index].copy)
					test_variant.universal_variant.teams = TRUE;
				hosted_glassed = both[index].lobby;
				map = server_map_row(both[index].lobby ? GLASSED_ISLAND_LEVEL : multiplayer_maps[1]);
				CHECK(!strcmp(value_of(map), "The Silent Cartographer"), "row %d's map shown as %s", index, value_of(map));
				CHECK(opens_of(map) == MENU_TABLE_OPENS_PLAIN, "row %d's MAP row drawn to step", index);
				CHECK(!step_row(map, 1, FALSE) && !step_row(map, -1, FALSE) && map_chosen == NONE, "row %d stepped to %d",
					index, map_chosen);
				CHECK(!step_row(map, 1, TRUE) && !screens_opened, "row %d opened %s", index, screen_opened);
				CHECK(strstr(host_setup.rows[map].help, both[index].copy ? "Another gametype gets your own map back" :
					"once these rules are applied"), "row %d says: %s", index, host_setup.rows[map].help);
			}
		}
		/* (neither: the host's own) */
		hosted_glassed = FALSE;
		gametype(_game_mode_none, 0);
		check_map_free("Slayer");
		return 0;
	}
	/* TEAM PLAY: no row on a Glassed or Duel gametype, which is Slayer on
	teams; one on teams already has it, to turn them off; every other mode has
	it as upstream has it. And the editor's OK, whichever screen it is on */
	CASE("team-play")
	{
		static short const ours[] = { _game_mode_glassed, _game_mode_duel };
		short index, mode, row;

		for (index = 0; index < NUMBEROF(ours); index++)
		{
			gametype(ours[index], 0);
			CHECK(row_labelled("TEAM PLAY") == NONE, "mode %d offered teams", ours[index]);
			test_variant.universal_variant.teams = TRUE;
			host_setup_rows_build();
			row = row_labelled("TEAM PLAY");
			CHECK(row != NONE && !strcmp(value_of(row), "YES"), "mode %d on teams with no way back", ours[index]);
			CHECK(strstr(host_setup.rows[row].help, "free for all"), "mode %d's TEAM PLAY says: %s", ours[index],
				host_setup.rows[row].help);
			step_row(row, 1, FALSE);
			host_setup_rows_build();
			CHECK(!test_variant.universal_variant.teams && row_labelled("TEAM PLAY") == NONE, "mode %d left on teams",
				ours[index]);
			for (screen_has_mode = FALSE; screen_has_mode <= TRUE; screen_has_mode++)
			{
				CHECK(gametype_options_save(NULL) && !test_variant.universal_variant.teams,
					"mode %d saved on teams (MODE's screen: %d)", ours[index], screen_has_mode);
			}
		}
		for (mode = _game_mode_none; mode < NUMBER_OF_GAME_MODES; mode++)
		{
			if (mode == _game_mode_glassed || mode == _game_mode_duel)
				continue;
			gametype(mode, 0);
			row = row_labelled("TEAM PLAY");
			CHECK(row != NONE && !strcmp(host_setup.rows[row].help, "Play on Red vs. Blue teams or Free for All."),
				"mode %d's TEAM PLAY row changed", mode);
			screen_has_mode = FALSE;
			gametype_options_save(NULL);
			CHECK(test_variant.universal_variant.teams, "mode %d's TEAM PLAY not saved", mode);
			screen_has_mode = TRUE;
			gametype_options_save(NULL);
			CHECK(test_variant.universal_variant.teams == (mode != _game_mode_gun_game && mode != _game_mode_royale),
				"mode %d's teams by MODE's screen: %d", mode, test_variant.universal_variant.teams);
		}
		/* (another engine's row as it was, Glassed's mode left under it) */
		gametype(_game_mode_glassed, 0);
		test_variant.game_engine_index = game_engine_oddball;
		host_setup_rows_build();
		CHECK(row_labelled("TEAM PLAY") != NONE, "Oddball without TEAM PLAY");
		gametype_options_save(NULL);
		CHECK(test_variant.universal_variant.teams, "Oddball's TEAM PLAY not saved");
		return 0;
	}
	/* TEAM & HUD: the rows for teams, FRIENDLY FIRE first, which do nothing in
	Glassed, are not there; the squads' row says what is true of them */
	CASE("team-tab")
	{
		static char const *const teamplay[] = { "FRIENDLY FIRE", "FRIENDLY FIRE PENALTY", "AUTO TEAM BALANCE",
			"FORCE TEAM SPAWNS" };
		short index, mode;

		for (mode = _game_mode_none; mode < NUMBER_OF_GAME_MODES; mode++)
		{
			gametype(mode, 0);
			host_setup.tab = HOST_SETUP_TAB_TEAM;
			host_setup_rows_build();
			CHECK(row_labelled("PLAYERS ON RADAR") != NONE, "mode %d without PLAYERS ON RADAR", mode);
			for (index = 0; index < NUMBEROF(teamplay); index++)
			{
				CHECK((row_labelled(teamplay[index]) == NONE) == (mode == _game_mode_glassed), "mode %d's %s row", mode,
					teamplay[index]);
			}
		}
		/* (on teams it is Slayer, whose friendly fire works) */
		gametype(_game_mode_glassed, 0);
		CHECK(strstr(host_setup.rows[row_labelled("SQUADS")].help, "Squad-mates can hurt each other"),
			"SQUADS does not say that squad-mates hurt each other");
		test_variant.universal_variant.teams = TRUE;
		host_setup.tab = HOST_SETUP_TAB_TEAM;
		host_setup_rows_build();
		CHECK(row_labelled("FRIENDLY FIRE") != NONE, "Team Slayer without FRIENDLY FIRE");
		return 0;
	}
	/* Duel's ROUNDS TO WIN: what the match plays to (the built-in's 3), stepped
	a round at a time and back; a number off its list said as it is */
	CASE("duel-rounds")
	{
		short rounds;

		royale_on = FALSE;
		gametype(_game_mode_duel, 0);
		test_variant.universal_variant.score_to_win = 3;
		rounds = row_labelled("ROUNDS TO WIN");
		CHECK(rounds != NONE, "Duel's rules tab without ROUNDS TO WIN");
		CHECK(!strcmp(value_of(rounds), "3"), "first to 3 shown as %s", value_of(rounds));
		step_row(rounds, 1, FALSE);
		CHECK(test_variant.universal_variant.score_to_win == 4 && !strcmp(value_of(rounds), "4"),
			"right from 3 gave %ld, shown as %s", test_variant.universal_variant.score_to_win, value_of(rounds));
		step_row(rounds, -1, FALSE);
		CHECK(test_variant.universal_variant.score_to_win == 3, "right and left from 3 gave %ld",
			test_variant.universal_variant.score_to_win);
		test_variant.universal_variant.score_to_win = 12;
		CHECK(!strcmp(value_of(rounds), "12"), "first to 12 shown as %s", value_of(rounds));
		test_variant.universal_variant.score_to_win = 0;
		CHECK(!strcmp(value_of(rounds), "UNLIMITED"), "no limit shown as %s", value_of(rounds));
		/* (Slayer's kills as upstream has them) */
		gametype(_game_mode_none, 0);
		test_variant.universal_variant.score_to_win = 50;
		rounds = row_labelled("KILLS TO WIN");
		CHECK(!strcmp(value_of(rounds), "50"), "Slayer's 50 kills shown as %s", value_of(rounds));
		step_row(rounds, 1, FALSE);
		CHECK(test_variant.universal_variant.score_to_win == 75, "right from 50 kills gave %ld",
			test_variant.universal_variant.score_to_win);
		return 0;
	}
	CASE("offered")
	{
		short row;

		/* (an offered mode steps as upstream's row has it) */
		royale_on = TRUE;
		gametype(_game_mode_royale, 0);
		row = row_labelled("SPECIAL MODE");
		CHECK(!strcmp(value_of(row), "ROYALE"), "Royale shown as %s", value_of(row));
		CHECK(row_labelled("BLEED OUT") != NONE && row_labelled("SQUADS") == NONE, "Royale's rows not its own");
		step_row(row, 1, FALSE);
		CHECK(test_options.mode == _game_mode_none, "right from Royale gave %d, not NONE", test_options.mode);
		gametype(_game_mode_swat, 0);
		row = row_labelled("SPECIAL MODE");
		CHECK(!strcmp(value_of(row), "SWAT"), "SWAT shown as %s", value_of(row));
		CHECK(opens_of(row) == MENU_TABLE_OPENS_NONE, "SWAT's SPECIAL MODE without its arrows");
		step_row(row, 1, FALSE);
		CHECK(test_options.mode == _game_mode_infection, "right from SWAT gave %d", test_options.mode);
		/* (Royale's own, hidden with game.royale off, as upstream has it) */
		royale_on = FALSE;
		gametype(_game_mode_royale, 0);
		row = row_labelled("SPECIAL MODE");
		CHECK(!strcmp(value_of(row), "NONE"), "a hidden Royale shown as %s", value_of(row));
		return 0;
	}
	CASE("select")
	{
		gametype(_game_mode_glassed, 0);
		CHECK(!strcmp(meta(), "GOAT H1 \xC2\xB7 SQUADS OF TWO"), "Glassed's squads read as %s", meta());
		gametype(_game_mode_glassed, 1);
		CHECK(!strcmp(meta(), "GOAT H1 \xC2\xB7 SOLOS"), "Glassed's solos read as %s", meta());
		gametype(_game_mode_duel, 0);
		CHECK(!strcmp(meta(), "GOAT H1 \xC2\xB7 FREE FOR ALL"), "Duel read as %s", meta());
		gametype(_game_mode_royale, 0);
		CHECK(!strcmp(meta(), "GOAT H1 \xC2\xB7 SQUADS OF TWO"), "Royale read as %s", meta());
		gametype(_game_mode_none, 0);
		test_variant.universal_variant.teams = TRUE;
		CHECK(!strcmp(meta(), "GOAT H1 \xC2\xB7 TEAMS"), "Team Slayer read as %s", meta());
		return 0;
	}
	fprintf(stderr, "no case %s\n", case_name);
	return 2;
}
