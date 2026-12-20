/*
GAMETYPE_EDITOR_KEEP_HOST.C (test)

The new host screens keep what the gametype editor keeps
(gametype_editor_keep.c): Host Server Setup's rows (host_server_setup_menu.inc's
host_setup_rows_build, host_setup_cell and host_setup_step_row) on a Glassed
or Duel gametype show its mode's name and leave it as it is, an offered mode
still steps, and Glassed's rules tab has its SQUADS, GULAG, VEHICLES and COVENANT rows; Host
Gametype Select's detail (host_gametype_select_menu.inc's
pc_menu_host_gt_value) says Glassed's squads. test_gametype_editor_keep_host.py
takes the code (under_test_types.inc, under_test.inc).
*/

#include <stddef.h>
#include <wchar.h>

#include "harness.h"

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

static struct game_variant test_variant;
static struct game_variant_options test_options;
static boolean royale_on;
static int sounds;

static struct game_variant *edit_variant(void) { return &test_variant; }
static struct game_variant_options *edit_options(void) { return &test_options; }
#define royale_enabled() (royale_on)

/* ---------- the rest of the screens' world, stubbed */

struct widget_instance;

#define MENU_TABLE_TEXT_LENGTH 64
#define MENU_TABLE_OPENS_PLAIN 1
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

#define PASSWORD_LENGTH 16
#define TEXT_FIELD_LENGTH 64
#define _multiplayer_mode_host_internet 2
static struct
{
	wchar_t game_name[32];
	char game_password[PASSWORD_LENGTH + 1];
	short mode;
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
#define hosting_cooperative() FALSE
#define server_settings_local_game() TRUE
#define server_settings_internet_host() FALSE
#define server_settings_private() FALSE
#define server_settings_private_set(private) ((void)0)
#define server_settings_game_mode() 0
#define server_settings_game_mode_set(mode) ((void)0)

/* (Host gametype select's: the chosen gametype is test_variant and
test_options; game_modes_variant_mode as game_modes.c has it, its settings
on) */
#define GAMETYPE_BANK_STANDARD 0
#define ROW_TEXT_LENGTH 64
#define _gametype_picture_unknown 0
static struct { short search_matches; char search[32]; short bank; short chosen; } host_gt;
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

/* a kept mode's row on the rules tab: shown by name; left, right and A
leave it */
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
		host_setup_step_row(NULL, row, -1, FALSE);
		CHECK(test_options.mode == mode, "left set %s's mode to %d", name, test_options.mode);
		host_setup_step_row(NULL, row, 1, FALSE);
		CHECK(test_options.mode == mode, "right set %s's mode to %d", name, test_options.mode);
		host_setup_step_row(NULL, row, 1, TRUE);
		CHECK(test_options.mode == mode, "A set %s's mode to %d", name, test_options.mode);
		CHECK(!test_variant.universal_variant.teams, "%s made a team game", name);
		CHECK(!strcmp(value_of(row), name), "%s shown as %s after the presses", name, value_of(row));
	}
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
		host_setup_step_row(NULL, squads, 1, FALSE);
		CHECK(test_options.glassed_squad == 1, "right did not make solos (%d)", test_options.glassed_squad);
		CHECK(!strcmp(value_of(squads), "SOLOS"), "solos shown as %s", value_of(squads));
		host_setup_step_row(NULL, squads, -1, FALSE);
		CHECK(test_options.glassed_squad == 0, "left did not make squads of two (%d)", test_options.glassed_squad);
		CHECK(!strcmp(value_of(gulag), "ON"), "the gulag shown as %s", value_of(gulag));
		host_setup_step_row(NULL, gulag, 1, FALSE);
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
		host_setup_step_row(NULL, vehicles, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_vehicles_bit),
			"right did not turn vehicles off (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(vehicles), "OFF"), "vehicles off shown as %s", value_of(vehicles));
		host_setup_step_row(NULL, vehicles, 1, FALSE);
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
		host_setup_step_row(NULL, covenant, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_covenant_bit),
			"right did not turn the Covenant off alone (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(covenant), "OFF") && !strcmp(value_of(vehicles), "ON"),
			"the Covenant off shown as %s, the vehicles as %s", value_of(covenant), value_of(vehicles));
		host_setup_step_row(NULL, vehicles, 1, FALSE);
		CHECK(test_options.glassed_left_out == (FLAG(_glassed_left_out_covenant_bit) |
			FLAG(_glassed_left_out_vehicles_bit)), "both off not both flags (%d)", test_options.glassed_left_out);
		host_setup_step_row(NULL, covenant, 1, FALSE);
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
		host_setup_step_row(NULL, marines, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_marines_bit),
			"right did not turn the Marines off alone (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(marines), "OFF") && !strcmp(value_of(covenant), "ON"),
			"the Marines off shown as %s, the Covenant as %s", value_of(marines), value_of(covenant));
		host_setup_step_row(NULL, covenant, 1, FALSE);
		CHECK(test_options.glassed_left_out == (FLAG(_glassed_left_out_marines_bit) |
			FLAG(_glassed_left_out_covenant_bit)), "both off not both flags (%d)", test_options.glassed_left_out);
		host_setup_step_row(NULL, marines, 1, FALSE);
		CHECK(test_options.glassed_left_out == FLAG(_glassed_left_out_covenant_bit),
			"right again did not turn the Marines on, the Covenant kept off (%d)", test_options.glassed_left_out);
		CHECK(!strcmp(value_of(marines), "ON"), "the Marines on again shown as %s", value_of(marines));
		CHECK(test_options.mode == _game_mode_glassed && test_options.glassed_squad == 0 && test_options.royale_gulag,
			"the MARINES row changed another option");
		gametype(_game_mode_royale, 0);
		CHECK(row_labelled("MARINES") == NONE, "Royale given Glassed's MARINES row");
		return 0;
	}
	/* Glassed's MAP row, locked; no score or time, which do not end it; and
	Duel's score, which counts rounds */
	CASE("map-and-limits")
	{
		struct game_variant_options before;
		short map, mode;

		royale_on = FALSE;
		gametype(_game_mode_glassed, 0);
		map = row_labelled("MAP");
		CHECK(map != NONE && map == row_labelled("GAME ENGINE") + 1, "Glassed's MAP row at %d", map);
		CHECK(!strcmp(value_of(map), "THE SILENT CARTOGRAPHER"), "the map shown as %s", value_of(map));
		before = test_options;
		CHECK(!host_setup_step_row(NULL, map, 1, FALSE) && !host_setup_step_row(NULL, map, -1, FALSE) &&
			!host_setup_step_row(NULL, map, 1, TRUE), "the MAP row stepped");
		CHECK(!memcmp(&before, &test_options, sizeof(before)), "the MAP row changed an option");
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
		/* (Glassed's mode on teams is Slayer) */
		gametype(_game_mode_glassed, 0);
		test_variant.universal_variant.teams = TRUE;
		host_setup_rows_build();
		CHECK(row_labelled("MAP") == NONE && row_labelled("KILLS TO WIN") != NONE, "Team Slayer's rows Glassed's");
		for (mode = _game_mode_none; mode < NUMBER_OF_GAME_MODES; mode++)
		{
			if (mode == _game_mode_glassed || mode == _game_mode_duel)
				continue;
			gametype(mode, 0);
			CHECK(row_labelled("MAP") == NONE && row_labelled("KILLS TO WIN") != NONE && row_labelled("TIME LIMIT") != NONE,
				"mode %d's rows changed", mode);
			CHECK(strstr(host_setup.rows[row_labelled("SPECIAL MODE")].help, "SWAT"), "mode %d's SPECIAL MODE", mode);
		}
		/* (Royale's GULAG row as it was) */
		gametype(_game_mode_royale, 0);
		CHECK(!strcmp(host_setup.rows[row_labelled("GULAG")].help,
			"Give eliminated players a 1v1 second chance in the Gulag."), "Royale's GULAG row changed");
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
		host_setup_step_row(NULL, row, 1, FALSE);
		CHECK(test_options.mode == _game_mode_none, "right from Royale gave %d, not NONE", test_options.mode);
		gametype(_game_mode_swat, 0);
		row = row_labelled("SPECIAL MODE");
		CHECK(!strcmp(value_of(row), "SWAT"), "SWAT shown as %s", value_of(row));
		host_setup_step_row(NULL, row, 1, FALSE);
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
