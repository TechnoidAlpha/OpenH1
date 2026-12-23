/*
THEATER_MENU.C

Theater film browser screen (port/assets/menus/screens/theater.xml) over
GOAT H1's demo files (port/linux/src/demo_files.h, port/linux/game/demo.h).

Lists recent films in demos/ and pinned films in demos/kept/, newest first,
with friendly map names, gametype/campaign mode, duration, compatibility
status, map preview art, and Watch / Pin / Delete / Auto-Record controls.
*/

#include "cseries.h"
#include "game/game.h"
#include "game/game_engine.h"
#include "interface/ui_widget.h"
#include "interface/ui_widget_event_handler_functions.h"
#include "saved games/player_profile.h"

#include "custom_edition_maps.h"
#include "demo.h"
#include "halo_menus.h"
#include "menu_table.h"
#include "theater.h"
#include "../src/demo_files.h"
#include "../src/port_config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

void platform_log(char const *format, ...);
void ui_widgets_close_all(void);
unsigned long system_milliseconds(void);
int pc_menu_theater_open(void);

#define THEATER_MENU_MAXIMUM 128
#define THEATER_MENU_DIMMED 0x8090A0FFUL
#define THEATER_DELETE_CONFIRM_MS 4000
#define SOUND_FORWARD 2
#define SOUND_BACK 3

struct theater_film
{
	struct demo_file_entry file;
	char path[512];
	struct demo_file_info info;
	boolean inspected;
};

static struct
{
	struct theater_film films[THEATER_MENU_MAXIMUM];
	short count;
	short first;
	short chosen;
	short delete_confirm;
	unsigned long delete_confirm_ms;
	boolean reopen_on_main_menu;
	boolean opened;
} theater_menu;

/* ---------- friendly map & mode formatting */

static struct
{
	char const *code;
	char const *title;
	short frame;
} const theater_campaign_maps[] =
{
	{ "a10", "The Pillar of Autumn", 0 },
	{ "a30", "Halo", 1 },
	{ "a50", "The Truth and Reconciliation", 2 },
	{ "b30", "The Silent Cartographer", 3 },
	{ "b40", "Assault on the Control Room", 4 },
	{ "c10", "343 Guilty Spark", 5 },
	{ "c20", "The Library", 6 },
	{ "c40", "Two Betrayals", 7 },
	{ "d20", "Keyes", 8 },
	{ "d40", "The Maw", 9 },
};

static struct
{
	char const *code;
	char const *title;
	short frame;
} const theater_mp_maps[] =
{
	{ "beavercreek", "Battle Creek", 0 },
	{ "sidewinder", "Sidewinder", 1 },
	{ "damnation", "Damnation", 2 },
	{ "ratrace", "Rat Race", 3 },
	{ "prisoner", "Prisoner", 4 },
	{ "hangemhigh", "Hang 'Em High", 5 },
	{ "chillout", "Chill Out", 6 },
	{ "carousel", "Derelict", 7 },
	{ "boardingaction", "Boarding Action", 8 },
	{ "bloodgulch", "Blood Gulch", 9 },
	{ "wizard", "Wizard", 10 },
	{ "putput", "Chiron TL-34", 11 },
	{ "longest", "Longest", 12 },
	{ "icefields", "Ice Fields", 13 },
	{ "deathisland", "Death Island", 14 },
	{ "dangercanyon", "Danger Canyon", 15 },
	{ "infinity", "Infinity", 16 },
	{ "timberland", "Timberland", 17 },
	{ "gephyrophobia", "Gephyrophobia", 18 },
};

static char const *theater_map_leaf(char const *map_name)
{
	char const *slash;
	char const *backslash;

	if (!map_name || !map_name[0])
		return "";
	slash = strrchr(map_name, '/');
	backslash = strrchr(map_name, '\\');
	if (backslash && (!slash || backslash > slash))
		slash = backslash;
	return slash ? slash + 1 : map_name;
}

static short theater_campaign_frame(char const *map_name)
{
	char const *leaf = theater_map_leaf(map_name);
	long i;

	for (i = 0; i < (long)NUMBEROF(theater_campaign_maps); i++)
	{
		if (!csstrcasecmp(leaf, theater_campaign_maps[i].code))
			return theater_campaign_maps[i].frame;
	}
	return NONE;
}

static short theater_mp_frame(char const *map_name)
{
	char const *leaf = theater_map_leaf(map_name);
	long i;
	short ce_index;

	for (i = 0; i < (long)NUMBEROF(theater_mp_maps); i++)
	{
		if (!csstrcasecmp(leaf, theater_mp_maps[i].code))
			return theater_mp_maps[i].frame;
	}
	ce_index = custom_edition_maps_display_index(map_name);
	if (ce_index != NONE)
		return ce_index;
	return NONE;
}

static void theater_map_display_name(char const *map_name, char *out, unsigned long size)
{
	char const *leaf = theater_map_leaf(map_name);
	long i;

	for (i = 0; i < (long)NUMBEROF(theater_campaign_maps); i++)
	{
		if (!csstrcasecmp(leaf, theater_campaign_maps[i].code))
		{
			snprintf(out, size, "%s", theater_campaign_maps[i].title);
			return;
		}
	}
	for (i = 0; i < (long)NUMBEROF(theater_mp_maps); i++)
	{
		if (!csstrcasecmp(leaf, theater_mp_maps[i].code))
		{
			snprintf(out, size, "%s", theater_mp_maps[i].title);
			return;
		}
	}
	snprintf(out, size, "%s", leaf[0] ? leaf : "Unknown Map");
}

static void theater_mode_display(struct demo_file_info const *info, char *out, unsigned long size)
{
	static char const *const difficulties[] = { "Easy", "Normal", "Heroic", "Legendary" };
	static char const *const engines[] = { "Multiplayer", "CTF", "Slayer", "Oddball", "King of the Hill", "Race" };

	if (!info)
	{
		snprintf(out, size, "-");
		return;
	}
	if (info->is_multiplayer || info->game_type > 0)
	{
		if (info->variant_name[0])
			snprintf(out, size, "%s", info->variant_name);
		else if (info->game_type >= 0 && info->game_type < (long)NUMBEROF(engines))
			snprintf(out, size, "%s", engines[info->game_type]);
		else
			snprintf(out, size, "Multiplayer");
		return;
	}
	if (info->connection == _game_connection_network_server)
		snprintf(out, size, "Co-op (%s)", difficulties[PIN(info->difficulty, 0, 3)]);
	else
		snprintf(out, size, "Campaign (%s)", difficulties[PIN(info->difficulty, 0, 3)]);
}

static void theater_duration_format(unsigned long ticks, char *out, unsigned long size)
{
	unsigned long seconds = ticks / TICKS_PER_SECOND;
	unsigned long mins = seconds / 60;
	unsigned long secs = seconds % 60;
	unsigned long hours = mins / 60;

	if (hours > 0)
		snprintf(out, size, "%lu:%02lu:%02lu", hours, mins % 60, secs);
	else
		snprintf(out, size, "%lu:%02lu", mins, secs);
}

static void theater_when_format(unsigned long modified, char *out, unsigned long size)
{
	time_t stamp = (time_t)modified;
	struct tm *local;

	if (!modified)
	{
		snprintf(out, size, "-");
		return;
	}
	local = localtime(&stamp);
	if (!local)
	{
		snprintf(out, size, "-");
		return;
	}
	snprintf(out, size, "%04d-%02d-%02d %02d:%02d",
		local->tm_year + 1900, local->tm_mon + 1, local->tm_mday,
		local->tm_hour, local->tm_min);
}

static void theater_size_format(unsigned long bytes, char *out, unsigned long size)
{
	if (bytes >= (1UL << 20))
		snprintf(out, size, "%.1f MB", (double)bytes / (double)(1UL << 20));
	else if (bytes >= 1024UL)
		snprintf(out, size, "%lu KB", (bytes + 512UL) / 1024UL);
	else
		snprintf(out, size, "%lu B", bytes);
}

/* ---------- film list management */

static void theater_menu_read(void)
{
	static struct demo_file_entry entries[THEATER_MENU_MAXIMUM];
	int listed;
	int i;

	theater_menu.count = 0;
	theater_menu.delete_confirm = NONE;
	listed = demo_files_list(entries, THEATER_MENU_MAXIMUM);
	for (i = 0; i < listed && theater_menu.count < THEATER_MENU_MAXIMUM; i++)
	{
		struct theater_film *film = &theater_menu.films[theater_menu.count];

		memset(film, 0, sizeof(*film));
		film->file = entries[i];
		if (!demo_files_path(entries[i].name, film->path, sizeof(film->path)))
			continue;
		film->inspected = demo_inspect_file(film->path, &film->info);
		theater_menu.count++;
	}
	if (theater_menu.chosen >= theater_menu.count)
		theater_menu.chosen = theater_menu.count > 0 ? (short)(theater_menu.count - 1) : 0;
	if (theater_menu.chosen < 0)
		theater_menu.chosen = 0;
}

static struct theater_film *theater_menu_chosen_film(void)
{
	if (theater_menu.chosen < 0 || theater_menu.chosen >= theater_menu.count)
		return NULL;
	return &theater_menu.films[theater_menu.chosen];
}

/* ---------- menu_table_source ("theater.films") */

static void theater_source_opened(void)
{
	theater_menu.opened = TRUE;
	theater_menu.first = 0;
	theater_menu.chosen = 0;
	theater_menu_read();
}

static void theater_source_update(struct menu_table_view *view)
{
	short shown = view->shown;
	short focused = view->focused;
	short rows = theater_menu.count;

	if (theater_menu.opened && shown > 0)
	{
		theater_menu.opened = FALSE;
		theater_menu.first = 0;
		theater_menu.chosen = 0;
		focused = 0;
		view->focus = 0;
	}
	if (rows <= 0)
	{
		theater_menu.first = 0;
		theater_menu.chosen = 0;
		view->count = 0;
		view->first = 0;
		view->chosen = NONE;
		return;
	}
	if (focused != NONE && !view->hover && focused == shown - 1 && theater_menu.first + shown < rows)
	{
		theater_menu.first++;
		view->focus = --focused;
	}
	else if (focused == 0 && !view->hover && theater_menu.first > 0)
	{
		theater_menu.first--;
		view->focus = ++focused;
	}
	theater_menu.first = (short)PIN(theater_menu.first, 0, MAX(0, rows - shown));
	if (focused != NONE && focused >= 0 && focused < shown)
	{
		short next_chosen = (short)(theater_menu.first + focused);

		if (next_chosen < rows)
		{
			if (next_chosen != theater_menu.chosen)
				theater_menu.delete_confirm = NONE;
			theater_menu.chosen = next_chosen;
		}
	}
	if (theater_menu.chosen >= rows)
		theater_menu.chosen = (short)(rows - 1);
	view->count = rows;
	view->first = theater_menu.first;
	view->chosen = theater_menu.chosen;
}

static void theater_source_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	struct theater_film const *film;
	char text[96];

	(void)focused;
	cell->frame = NONE;
	if (index < 0 || index >= theater_menu.count)
		return;
	film = &theater_menu.films[index];
	text[0] = '\0';
	if (!strcmp(column, "map"))
	{
		theater_map_display_name(film->info.map_name, text, sizeof(text));
		if (film->file.pinned)
			halo_menus_utf16("PIN", cell->badge, MENU_TABLE_BADGE_LENGTH);
	}
	else if (!strcmp(column, "mode"))
	{
		theater_mode_display(&film->info, text, sizeof(text));
	}
	else if (!strcmp(column, "length"))
	{
		if (!film->info.compatible)
			snprintf(text, sizeof(text), "OLD");
		else
			theater_duration_format(film->info.length_ticks, text, sizeof(text));
	}
	else if (!strcmp(column, "when"))
	{
		theater_when_format(film->file.modified, text, sizeof(text));
	}
	else
	{
		return;
	}
	halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
	if (!film->info.compatible)
		cell->color = THEATER_MENU_DIMMED;
}

static int theater_source_heading(short index, unsigned short *words, short size)
{
	(void)index;
	(void)words;
	(void)size;
	return 0;
}

struct menu_table_source const theater_menu_source =
{
	theater_source_update, theater_source_heading, theater_source_cell, theater_source_opened,
};

/* ---------- screen bindings ("theater.*") */

int theater_menu_value(char const *name, char *value, unsigned long size)
{
	struct theater_film const *film = theater_menu_chosen_film();

	value[0] = '\0';
	if (!strcmp(name, "theater.active"))
	{
		if (!theater_active())
			return 0;
		snprintf(value, size, "yes");
		return 1;
	}
	if (!strcmp(name, "theater.inactive"))
	{
		if (theater_active())
			return 0;
		snprintf(value, size, "yes");
		return 1;
	}
	if (!strcmp(name, "theater.hud_label"))
	{
		snprintf(value, size, "%s", theater_hud_hidden() ? "SHOW THEATER HUD" : "HIDE THEATER HUD");
		return 1;
	}
	if (!strcmp(name, "theater.detail"))
	{
		boolean rec = config_boolean("demo.record") != 0;

		snprintf(value, size, "%d %s  ·  AUTO-RECORD %s",
			(int)theater_menu.count, theater_menu.count == 1 ? "FILM" : "FILMS",
			rec ? "ON" : "OFF");
		return 1;
	}
	if (!strcmp(name, "theater.record"))
	{
		snprintf(value, size, "%s", config_boolean("demo.record") ? "REC: ON" : "REC: OFF");
		return 1;
	}
	if (!strcmp(name, "theater.empty"))
	{
		snprintf(value, size, "%s",
			config_boolean("demo.record")
				? "Theater is in beta. Play a campaign mission, bot match, or hosted game to record a film here. Note: recordings are not compatible across version updates yet."
				: "Theater is in beta. Turn Auto-Record ON below to record matches here. Note: recordings are not compatible across version updates yet.");
		return 1;
	}
	if (!strcmp(name, "theater.beta_note"))
	{
		snprintf(value, size, "Theater is in beta — films will not carry across version updates yet.");
		return 1;
	}
	if (!film)
		return 0;

	if (!strcmp(name, "theater.chosen"))
		snprintf(value, size, "yes");
	else if (!strcmp(name, "theater.map"))
		theater_map_display_name(film->info.map_name, value, size);
	else if (!strcmp(name, "theater.mode"))
		theater_mode_display(&film->info, value, size);
	else if (!strcmp(name, "theater.length"))
		theater_duration_format(film->info.length_ticks, value, size);
	else if (!strcmp(name, "theater.when"))
		theater_when_format(film->file.modified, value, size);
	else if (!strcmp(name, "theater.size"))
		theater_size_format(film->file.size, value, size);
	else if (!strcmp(name, "theater.rate"))
	{
		if (film->info.rate > 0)
			snprintf(value, size, "%ld Hz  ·  %s", film->info.rate,
				film->file.pinned ? "Pinned" : "Recent");
		else
			snprintf(value, size, "%s", film->file.pinned ? "Pinned" : "Recent");
	}
	else if (!strcmp(name, "theater.unavailable"))
	{
		if (!film->info.compatible && film->info.incompatible_reason[0])
			snprintf(value, size, "%s", film->info.incompatible_reason);
	}
	else if (!strcmp(name, "theater.available"))
	{
		if (film->info.compatible)
			snprintf(value, size, "yes");
	}
	else if (!strcmp(name, "theater.pin"))
		snprintf(value, size, "%s", film->file.pinned ? "UNPIN" : "PIN");
	else if (!strcmp(name, "theater.delete"))
	{
		boolean confirming = theater_menu.delete_confirm == theater_menu.chosen &&
			system_milliseconds() - theater_menu.delete_confirm_ms < THEATER_DELETE_CONFIRM_MS;

		snprintf(value, size, "%s", confirming ? "CONFIRM?" : "DELETE");
	}
	else if (!strcmp(name, "theater.play"))
		snprintf(value, size, "WATCH FILM");
	else if (!strcmp(name, "theater.picture.mission"))
	{
		short frame = theater_campaign_frame(film->info.map_name);

		if (frame != NONE)
			snprintf(value, size, "%d", (int)frame);
	}
	else if (!strcmp(name, "theater.picture.map"))
	{
		short frame;

		if (theater_campaign_frame(film->info.map_name) != NONE)
			return 0;
		frame = theater_mp_frame(film->info.map_name);
		if (frame != NONE)
			snprintf(value, size, "%d", (int)frame);
	}
	else
		return 0;
	return value[0] != '\0';
}

/* ---------- screen actions ("theater *") */

int theater_menu_action(struct widget_instance *widget, struct event_record *event,
	char const *name, short row, int *deleted)
{
	struct theater_film *film;

	(void)widget;
	(void)event;
	if (deleted)
		*deleted = FALSE;

	/* In-game Theater pause menu actions */
	if (!strcmp(name, "theater restart"))
	{
		demo_playback_restart();
		ui_widgets_close_all();
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	if (!strcmp(name, "theater hud"))
	{
		theater_toggle_hud();
		ui_widgets_close_all();
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	if (!strcmp(name, "theater exit"))
	{
		ui_widgets_close_all();
		theater_exit_to_browser();
		return TRUE;
	}
	if (!strcmp(name, "theater main menu"))
	{
		ui_widgets_close_all();
		theater_exit_to_main_menu();
		return TRUE;
	}

	/* Theater browser actions */
	if (!strcmp(name, "theater record"))
	{
		boolean next = !config_boolean("demo.record");

		config_write("demo.record", next ? "true" : "false");
		demo_settings_reload();
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		platform_log("theater: auto-record set to %s", next ? "ON" : "OFF");
		return TRUE;
	}

	if (row != NONE && theater_menu.first + row >= 0 && theater_menu.first + row < theater_menu.count)
		theater_menu.chosen = (short)(theater_menu.first + row);
	film = theater_menu_chosen_film();

	if (!strcmp(name, "theater play"))
	{
		if (!film || !film->info.compatible)
		{
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		platform_log("theater: launching film %s", film->path);
		if (!demo_play_file(film->path))
		{
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		theater_menu.opened = FALSE;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		ui_widgets_close_all();
		return TRUE;
	}
	if (!strcmp(name, "theater pin"))
	{
		int next_pin;

		if (!film)
		{
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		next_pin = !film->file.pinned;
		if (!demo_files_pin(film->file.name, next_pin))
		{
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		film->file.pinned = next_pin;
		demo_files_path(film->file.name, film->path, sizeof(film->path));
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	if (!strcmp(name, "theater delete"))
	{
		if (!film)
		{
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		if (theater_menu.delete_confirm != theater_menu.chosen ||
			system_milliseconds() - theater_menu.delete_confirm_ms >= THEATER_DELETE_CONFIRM_MS)
		{
			theater_menu.delete_confirm = theater_menu.chosen;
			theater_menu.delete_confirm_ms = system_milliseconds();
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return TRUE;
		}
		theater_menu.delete_confirm = NONE;
		if (!demo_files_delete(film->file.name))
		{
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		theater_menu_read();
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	return FALSE;
}

void theater_menu_request_reopen(void)
{
	theater_menu.reopen_on_main_menu = TRUE;
	theater_menu.opened = FALSE;
}

void theater_menu_on_main_menu(boolean main_menu_loaded)
{
	if (!theater_menu.reopen_on_main_menu || !main_menu_loaded)
		return;
	if (pc_menu_theater_open())
		theater_menu.reopen_on_main_menu = FALSE;
}
