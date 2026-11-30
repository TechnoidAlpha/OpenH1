/*
CHECKPOINT_MENU.INC

Choose Mission's CONTINUE FROM... (#1443): the hand-written screen
port/assets/menus/screens/checkpoints.xml over the kept checkpoints of
player 1's profile (checkpoint_history.c), included by menu_functions.c after
campaign_menu.inc and coop_menu.inc, whose campaign start and co-op HOST it
uses.

- The table (row source "checkpoints"): the kept checkpoints by level, the
  campaign's order, each level a heading, newest first under it: when it was
  saved, its chapter, difficulty and players, a PIN pill after the time of one
  kept for good, and one that cannot be loaded dimmed. It opens on the
  mission Choose Mission had chosen, its newest.
- The panel (checkpoints.* bindings): the chosen one's screenshot (the
  picture set "checkpoint": the menus' bitmap screens/checkpoint_shot, its
  texture the screenshot's, checkpoint_menu_shot_show), its level, chapter,
  difficulty and time, its players, and why it cannot be loaded.
- A on a row, CONTINUE ("checkpoints play"): solo, the mission at its
  difficulty, going on from it as the map starts (as the Campaign menu's
  CONTINUE starts its saved game: game_state.c); co-op's HOST, WHO CAN JOIN
  next, the game hosted going on from it as CONTINUE goes on from coopsave.bin
  (network_coop.c). Y ("checkpoints pin"): kept for good, or no longer.
- Host Controls' CHECKPOINTS (the co-op host's, in a level: its GAME tab's
  CHECKPOINTS..., the console's "host_controls checkpoints"): the same
  screen, titled CHECKPOINTS, of this level's kept checkpoints alone, newest
  first. A twice (REVERT TO THIS, then PRESS AGAIN within 5 seconds) reverts
  every machine to the one chosen, as the pause menu's Restart at checkpoint
  reverts them (network_coop.c's network_coop_restart_at_kept); Y pins it,
  the newest (the last checkpoint) chosen as the screen opens.
*/

#define CHECKPOINT_SHOT_BITMAP "pc\\screens\\checkpoint_shot"

/* (console.c) */
void console_warning(const char *format, ...);
#define CHECKPOINT_MENU_ROWS (CHECKPOINT_HISTORY_MAXIMUM + 11)
/* an unavailable row's words (the table's dimmed grey) */
#define CHECKPOINT_MENU_DIMMED 0x8090A0FFUL
/* milliseconds REVERT TO THIS's second press confirms in */
#define CHECKPOINT_MENU_CONFIRM_TIME 5000

/* (menu_files.c: a menu bitmap's texture drawn from these pixels) */
void halo_menus_art_set_pixels(void const *texture, unsigned char *rgba, unsigned long width, unsigned long height);

static struct
{
	/* opened from co-op's HOST (WHO CAN JOIN next), else solo; from Host
	Controls in a level (its kept checkpoints alone: a revert), and the row a
	first press of REVERT TO THIS chose (NONE: none) and when */
	boolean coop;
	boolean in_game;
	short confirm;
	unsigned long confirm_time;
	short controller;
	/* the level Choose Mission had chosen (NONE: CUSTOM's), focused first */
	short level;
	boolean opened;
	/* the kept checkpoints, and the table's rows: a heading's level
	(-1 - level), else an entry's index */
	struct checkpoint_entry entries[CHECKPOINT_HISTORY_MAXIMUM];
	short count;
	short rows[CHECKPOINT_MENU_ROWS];
	short row_count;
	short first;
	short chosen;
	/* the screenshot shown in the panel's picture (its base; empty: none),
	and whether the chosen one has one */
	char shown[CHECKPOINT_BASE_LENGTH];
	boolean shot;
} checkpoint_menu;

static boolean checkpoint_menu_heading(short row)
{
	return row >= 0 && row < checkpoint_menu.row_count && checkpoint_menu.rows[row] < 0;
}

static struct checkpoint_entry *checkpoint_menu_entry(short row)
{
	if (row < 0 || row >= checkpoint_menu.row_count || checkpoint_menu.rows[row] < 0)
		return NULL;
	return &checkpoint_menu.entries[checkpoint_menu.rows[row]];
}

/* the list read again, the rows made: a heading for each level */
static void checkpoint_menu_read(void)
{
	short index, level = NONE - 1;

	checkpoint_menu.count = (short)checkpoint_history_list(checkpoint_menu.entries, CHECKPOINT_HISTORY_MAXIMUM);
	checkpoint_menu.row_count = 0;
	checkpoint_menu.confirm = NONE;
	/* (Host Controls': this level's alone) */
	if (checkpoint_menu.in_game)
	{
		char const *map_name = tag_get_name(global_scenario_index);
		short kept = 0;

		for (index = 0; index < checkpoint_menu.count; index++)
		{
			if (!strcmp(checkpoint_menu.entries[index].label.map_name, map_name))
				checkpoint_menu.entries[kept++] = checkpoint_menu.entries[index];
		}
		checkpoint_menu.count = kept;
	}
	for (index = 0; index < checkpoint_menu.count && checkpoint_menu.row_count < CHECKPOINT_MENU_ROWS - 1; index++)
	{
		if (checkpoint_menu.entries[index].label.level != level)
		{
			level = checkpoint_menu.entries[index].label.level;
			checkpoint_menu.rows[checkpoint_menu.row_count++] = (short)(-1 - level);
		}
		checkpoint_menu.rows[checkpoint_menu.row_count++] = index;
	}
}

/* "port campaign history" (Choose Mission's X, CONTINUE FROM...): the
screen's list read, the chosen mission's newest first */
static boolean checkpoint_menu_open(short controller, short level)
{
	struct player_profile profile;

	if (!campaign_profile(controller, &profile))
		return campaign_fail();
	checkpoint_menu.coop = coop_host_choosing();
	checkpoint_menu.in_game = FALSE;
	checkpoint_menu.controller = controller;
	checkpoint_menu.level = level;
	checkpoint_menu.opened = TRUE;
	checkpoint_menu.first = 0;
	checkpoint_menu.chosen = NONE;
	checkpoint_menu_read();
	ui_play_audio_feedback_sound(SOUND_FORWARD);
	return TRUE;
}

/* Host Controls' CHECKPOINTS (its GAME tab's row; widget: NULL, the
console's): the screen opened on this level's kept checkpoints, the newest
first; FALSE if this machine is no co-op host in a level */
static boolean checkpoint_menu_in_game_ready(void)
{
	if (!network_coop_active() || game_connection() != _game_connection_network_server)
	{
		console_warning("host_controls checkpoints: only the host of a co-op game under way has them");
		return FALSE;
	}
	checkpoint_menu.coop = TRUE;
	checkpoint_menu.in_game = TRUE;
	checkpoint_menu.controller = 0;
	checkpoint_menu.level = main_get_solo_level_from_name(tag_get_name(global_scenario_index));
	checkpoint_menu.opened = TRUE;
	checkpoint_menu.first = 0;
	checkpoint_menu.chosen = NONE;
	checkpoint_menu_read();
	return TRUE;
}

boolean pc_menu_checkpoints_open_in_game(struct widget_instance *widget, boolean *widget_deleted)
{
	*widget_deleted = FALSE;
	if (!checkpoint_menu_in_game_ready())
		return FALSE;
	if (widget)
		return ui_widget_port_open(widget, "pc\\screens\\checkpoints", widget_deleted);
	return ui_widget_load_by_name_or_tag("pc\\screens\\checkpoints", NONE, NULL, 0, NONE, NONE, NONE) != NULL;
}

/* the chosen one's screenshot made the panel's picture's texture, once
it changes (none: the picture gone, its binding with no value) */
static void checkpoint_menu_shot_show(void)
{
	struct checkpoint_entry const *entry = checkpoint_menu_entry(checkpoint_menu.chosen);
	long tag_index;
	struct bitmap_group *group;
	unsigned char *rgba;
	unsigned long width = 0, height = 0;

	if (!entry)
	{
		checkpoint_menu.shot = FALSE;
		checkpoint_menu.shown[0] = 0;
		return;
	}
	if (!strcmp(checkpoint_menu.shown, entry->base))
		return;
	snprintf(checkpoint_menu.shown, sizeof(checkpoint_menu.shown), "%s", entry->base);
	checkpoint_menu.shot = FALSE;
	tag_index = tag_loaded(BITMAP_GROUP_TAG, CHECKPOINT_SHOT_BITMAP);
	if (tag_index == NONE || !(group = bitmap_group_get(tag_index)) || group->bitmaps.count < 1 ||
		!((struct bitmap_data *)group->bitmaps.address)->hardware_format)
	{
		return;
	}
	rgba = checkpoint_history_shot(entry->base, &width, &height);
	if (!rgba)
		return;
	/* (the texture takes the pixels) */
	halo_menus_art_set_pixels(((struct bitmap_data *)group->bitmaps.address)->hardware_format, rgba, width, height);
	checkpoint_menu.shot = TRUE;
}

/* ---- the row source "checkpoints" */

static void checkpoint_source_opened(void)
{
	/* (read again: the files may have changed since, a screen opened by
	debug.menu_open too) */
	checkpoint_menu.opened = TRUE;
	checkpoint_menu.shown[0] = 0;
	checkpoint_menu_read();
}

static void checkpoint_source_update(struct menu_table_view *view)
{
	short shown = view->shown, focused = view->focused;
	short rows = checkpoint_menu.row_count;

	/* (as it opens: the chosen mission's newest, else the first) */
	if (checkpoint_menu.opened && shown > 0)
	{
		short row, start = rows > 1 ? 1 : 0;

		checkpoint_menu.opened = FALSE;
		for (row = 0; row < rows; row++)
		{
			if (checkpoint_menu_heading(row) && -1 - checkpoint_menu.rows[row] == checkpoint_menu.level &&
				row + 1 < rows)
			{
				start = (short)(row + 1);
				break;
			}
		}
		checkpoint_menu.chosen = start;
		checkpoint_menu.first = (short)PIN(start - 1, 0, MAX(0, rows - shown));
		focused = (short)(checkpoint_menu.chosen - checkpoint_menu.first);
		view->focus = focused;
	}
	if (focused != NONE && focused == shown - 1 && checkpoint_menu.first + shown < rows && list_scrolls_at_end())
	{
		checkpoint_menu.first++;
		view->focus = --focused;
	}
	else if (focused == 0 && checkpoint_menu.first > 0 && list_scrolls_at_end())
	{
		checkpoint_menu.first--;
		view->focus = ++focused;
	}
	checkpoint_menu.first = (short)PIN(checkpoint_menu.first, 0, MAX(0, rows - shown));
	/* (a heading given the focus: the row past it, the way the focus went) */
	if (focused != NONE && !view->hover && checkpoint_menu_heading((short)(checkpoint_menu.first + focused)))
	{
		short index = (short)(checkpoint_menu.first + focused);

		index = (short)(checkpoint_menu.chosen > index && index > 0 ? index - 1 : index + 1);
		if (index >= rows)
			index = (short)(rows - 1);
		if (checkpoint_menu_heading(index) && index + 1 < rows)
			index++;
		checkpoint_menu.first = (short)PIN(checkpoint_menu.first, index - shown + 1, index);
		focused = (short)(index - checkpoint_menu.first);
		view->focus = focused;
	}
	if (focused != NONE && focused >= 0 && focused < shown &&
		!checkpoint_menu_heading((short)(checkpoint_menu.first + focused)))
	{
		checkpoint_menu.chosen = (short)(checkpoint_menu.first + focused);
	}
	if (checkpoint_menu.chosen >= rows || checkpoint_menu_heading(checkpoint_menu.chosen))
		checkpoint_menu.chosen = rows > 1 ? 1 : NONE;
	view->count = rows;
	view->first = checkpoint_menu.first;
	view->chosen = rows ? checkpoint_menu.chosen : NONE;
	checkpoint_menu_shot_show();
}

/* a level's name, UTF-8 (the campaign's words) */
static void checkpoint_menu_level_name(short level, char *text, long size)
{
	wchar_t wide[MISSION_TEXT_LENGTH];
	long index;

	if (level < 0 || level >= 10)
	{
		snprintf(text, (size_t)size, "Other");
		return;
	}
	campaign_level_title(level, TRUE, wide, MISSION_TEXT_LENGTH);
	for (index = 0; index < size - 1 && wide[index]; index++)
		text[index] = wide[index] < 0x80 ? (char)wide[index] : '?';
	text[index] = 0;
}

static int checkpoint_source_heading(short index, unsigned short *words, short size)
{
	char text[96];

	if (!checkpoint_menu_heading(index))
		return FALSE;
	checkpoint_menu_level_name((short)(-1 - checkpoint_menu.rows[index]), text, sizeof(text));
	halo_menus_utf16(text, words, size);
	return TRUE;
}

/* when it was saved, as a player says it: "13:54" (today), "Nov 29 13:54",
"Nov 29, 2025" */
static void checkpoint_menu_when(struct checkpoint_label const *label, char *text, long size)
{
	static char const *const months[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct",
		"Nov", "Dec" };
	time_t saved = (time_t)label->saved_time, now = time(NULL);
	struct tm when, today;
	struct tm const *moment = localtime(&now);

	if (!moment)
	{
		snprintf(text, (size_t)size, "?");
		return;
	}
	today = *moment;
	moment = localtime(&saved);
	if (!moment)
	{
		snprintf(text, (size_t)size, "?");
		return;
	}
	when = *moment;
	if (when.tm_year == today.tm_year && when.tm_yday == today.tm_yday)
		snprintf(text, (size_t)size, "%02d:%02d", when.tm_hour, when.tm_min);
	else if (when.tm_year == today.tm_year)
		snprintf(text, (size_t)size, "%s %d  %02d:%02d", months[PIN(when.tm_mon, 0, 11)], when.tm_mday, when.tm_hour,
			when.tm_min);
	else
		snprintf(text, (size_t)size, "%s %d, %d", months[PIN(when.tm_mon, 0, 11)], when.tm_mday, when.tm_year + 1900);
}

/* the players' names, "Alpha, Bravo" ("Alpha, Bravo +2" past what fits) */
static void checkpoint_menu_players(struct checkpoint_label const *label, char *text, long size)
{
	short player;
	long length = 0;

	text[0] = 0;
	for (player = 0; player < label->player_count && player < CHECKPOINT_LABEL_PLAYERS; player++)
	{
		char name[CHECKPOINT_LABEL_NAME_LENGTH * 3 + 1];
		short index;
		long name_length = 0;

		for (index = 0; index < CHECKPOINT_LABEL_NAME_LENGTH && label->players[player][index]; index++)
		{
			unsigned short c = label->players[player][index];

			name[name_length++] = c < 0x80 && c >= ' ' ? (char)c : '?';
		}
		name[name_length] = 0;
		if (length + name_length + 8 >= size)
		{
			snprintf(text + length, (size_t)(size - length), " +%d", label->player_count - player);
			return;
		}
		length += snprintf(text + length, (size_t)(size - length), "%s%s", player ? ", " : "", name);
	}
}

static void checkpoint_menu_chapter(struct checkpoint_label const *label, char *text, long size)
{
	long index;

	for (index = 0; index < size - 1 && index < CHECKPOINT_LABEL_CHAPTER_LENGTH && label->chapter[index]; index++)
		text[index] = label->chapter[index] < 0x80 ? (char)label->chapter[index] : '?';
	text[index] = 0;
}

static void checkpoint_menu_difficulty(short difficulty, char *text, long size)
{
	static char const *const names[] = { "Easy", "Normal", "Heroic", "Legendary" };

	snprintf(text, (size_t)size, "%s", names[PIN(difficulty, 0, 3)]);
}

static void checkpoint_source_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	struct checkpoint_entry const *entry = checkpoint_menu_entry(index);
	char text[96];

	(void)focused;
	cell->frame = NONE;
	if (!entry)
		return;
	text[0] = 0;
	if (!strcmp(column, "when"))
	{
		checkpoint_menu_when(&entry->label, text, sizeof(text));
		if (entry->label.flags & FLAG(_checkpoint_label_pinned_bit))
			halo_menus_utf16("PIN", cell->badge, MENU_TABLE_BADGE_LENGTH);
	}
	else if (!strcmp(column, "chapter"))
	{
		checkpoint_menu_chapter(&entry->label, text, sizeof(text));
		if (!text[0])
			snprintf(text, sizeof(text), "-");
	}
	else if (!strcmp(column, "difficulty"))
		checkpoint_menu_difficulty(entry->label.difficulty, text, sizeof(text));
	else if (!strcmp(column, "players"))
	{
		if (entry->availability != _checkpoint_available)
			snprintf(text, sizeof(text), "UNAVAILABLE");
		else
			checkpoint_menu_players(&entry->label, text, sizeof(text));
	}
	else
		return;
	halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
	if (entry->availability != _checkpoint_available)
		cell->color = CHECKPOINT_MENU_DIMMED;
}

struct menu_table_source const pc_menu_checkpoint_source =
{
	checkpoint_source_update, checkpoint_source_heading, checkpoint_source_cell, checkpoint_source_opened,
};

/* a checkpoints.* binding's value (UTF-8; nonzero if it has one): the chosen
one's level, chapter, difficulty, time, players, why it cannot be loaded,
its screenshot's frame; PIN's words; the band's detail and the words for
none */
int pc_menu_checkpoint_value(char const *name, char *value, unsigned long size)
{
	struct checkpoint_entry const *entry = checkpoint_menu_entry(checkpoint_menu.chosen);

	value[0] = 0;
	if (!strcmp(name, "checkpoints.detail"))
	{
		snprintf(value, size, "%s  ·  %d KEPT", checkpoint_menu.in_game ? "THIS LEVEL" :
			checkpoint_menu.coop ? "CO-OP HOST" : "SOLO", checkpoint_menu.count);
		return 1;
	}
	if (!strcmp(name, "checkpoints.title"))
	{
		snprintf(value, size, "%s", checkpoint_menu.in_game ? "CHECKPOINTS" : "CONTINUE FROM");
		return 1;
	}
	if (!strcmp(name, "checkpoints.empty"))
	{
		snprintf(value, size, "No checkpoints kept yet. Each one the campaign saves is kept here.");
		return 1;
	}
	if (!entry)
		return 0;
	if (!strcmp(name, "checkpoints.level"))
		checkpoint_menu_level_name(entry->label.level, value, (long)size);
	else if (!strcmp(name, "checkpoints.chapter"))
		checkpoint_menu_chapter(&entry->label, value, (long)size);
	else if (!strcmp(name, "checkpoints.difficulty"))
		checkpoint_menu_difficulty(entry->label.difficulty, value, (long)size);
	else if (!strcmp(name, "checkpoints.when"))
		checkpoint_menu_when(&entry->label, value, (long)size);
	else if (!strcmp(name, "checkpoints.players"))
		checkpoint_menu_players(&entry->label, value, (long)size);
	else if (!strcmp(name, "checkpoints.kind"))
		snprintf(value, size, "%s", entry->label.flags & FLAG(_checkpoint_label_coop_bit) ? "Co-op" : "Solo");
	else if (!strcmp(name, "checkpoints.unavailable"))
	{
		char const *reason = checkpoint_history_unavailable_reason(entry->availability);

		snprintf(value, size, "%s", reason ? reason : "");
	}
	else if (!strcmp(name, "checkpoints.available"))
		snprintf(value, size, "%s", entry->availability == _checkpoint_available ? "yes" : "");
	else if (!strcmp(name, "checkpoints.pinned"))
		snprintf(value, size, "%s", entry->label.flags & FLAG(_checkpoint_label_pinned_bit) ? "yes" : "");
	else if (!strcmp(name, "checkpoints.pin"))
		snprintf(value, size, "%s", entry->label.flags & FLAG(_checkpoint_label_pinned_bit) ? "UNPIN" : "PIN");
	else if (!strcmp(name, "checkpoints.chosen"))
		snprintf(value, size, "yes");
	else if (!strcmp(name, "checkpoints.play"))
	{
		boolean confirming = checkpoint_menu.confirm == checkpoint_menu.chosen &&
			system_milliseconds() - checkpoint_menu.confirm_time < CHECKPOINT_MENU_CONFIRM_TIME;

		snprintf(value, size, "%s", !checkpoint_menu.in_game ? "CONTINUE" : confirming ? "PRESS AGAIN" :
			"REVERT TO THIS");
	}
	else if (!strcmp(name, "checkpoints.shot"))
		snprintf(value, size, "%s", checkpoint_menu.shot ? "0" : "");
	else
		return 0;
	return value[0] != 0;
}

/* CONTINUE: solo, the mission started at its difficulty, going on from the
kept checkpoint; co-op's HOST, WHO CAN JOIN, the game hosted going on from it */
static boolean checkpoint_menu_play(struct widget_instance *widget, struct checkpoint_entry const *entry,
	boolean *widget_deleted)
{
	struct player_profile profile;

	*widget_deleted = FALSE;
	if (!entry || entry->availability != _checkpoint_available)
		return campaign_fail();
	/* (Host Controls': pressed twice, every machine reverts to it) */
	if (checkpoint_menu.in_game)
	{
		if (checkpoint_menu.confirm != checkpoint_menu.chosen ||
			system_milliseconds() - checkpoint_menu.confirm_time >= CHECKPOINT_MENU_CONFIRM_TIME)
		{
			checkpoint_menu.confirm = checkpoint_menu.chosen;
			checkpoint_menu.confirm_time = system_milliseconds();
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return TRUE;
		}
		checkpoint_menu.confirm = NONE;
		if (!network_coop_restart_at_kept(entry->base))
			return campaign_fail();
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		/* (back to the game, which reverts) */
		ui_widgets_close_all();
		return TRUE;
	}
	if (checkpoint_menu.coop)
	{
		snprintf(coop_host.map, sizeof(coop_host.map), "%s", entry->label.map_name);
		coop_host.difficulty = (short)PIN(entry->label.difficulty, 0, NUMBER_OF_DIFFICULTIES - 1);
		coop_host.continuing = TRUE;
		snprintf(coop_host.kept, sizeof(coop_host.kept), "%s", entry->base);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return ui_widget_port_open(widget, COOP_WHO_NAME, widget_deleted);
	}
	if (!campaign_profile(checkpoint_menu.controller, &profile))
		return campaign_fail();
	checkpoint_history_request(entry->base, entry->label.map_name);
	platform_log("menus: continuing from the kept checkpoint %s", entry->base);
	campaign_start(entry->label.map_name, entry->label.difficulty, checkpoint_menu.controller);
	return TRUE;
}

/* the screen's actions ("checkpoints play", "checkpoints pin"; row: the
table's row it is for, NONE the chosen one): FALSE if it did nothing */
int pc_menu_checkpoint_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted)
{
	struct checkpoint_entry *entry;
	boolean widget_deleted = FALSE;

	(void)event;
	*deleted = FALSE;
	if (row != NONE && !checkpoint_menu_heading((short)(checkpoint_menu.first + row)) &&
		checkpoint_menu_entry((short)(checkpoint_menu.first + row)))
	{
		checkpoint_menu.chosen = (short)(checkpoint_menu.first + row);
	}
	entry = checkpoint_menu_entry(checkpoint_menu.chosen);
	if (!strcmp(name, "checkpoints play"))
	{
		boolean result = checkpoint_menu_play(widget, entry, &widget_deleted);

		*deleted = widget_deleted;
		return result;
	}
	if (!strcmp(name, "checkpoints pin"))
	{
		boolean pinned;

		if (!entry)
			return campaign_fail();
		pinned = !(entry->label.flags & FLAG(_checkpoint_label_pinned_bit));
		if (!checkpoint_history_pin(entry->base, pinned))
			return campaign_fail();
		if (pinned)
			entry->label.flags |= FLAG(_checkpoint_label_pinned_bit);
		else
			entry->label.flags &= ~FLAG(_checkpoint_label_pinned_bit);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	return FALSE;
}
