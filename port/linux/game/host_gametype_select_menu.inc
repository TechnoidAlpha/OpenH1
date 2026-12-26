/* ---------- Host gametype select (screens/host_gametype_select.xml,
docs/menu_screens.md): in place of gametype_select_screen_wrapper under the new
menu engine. Included by menu_functions.c after host_map_select_menu.inc.

Uses menu_scroll.c (<table style="plate" scroll="pixel">) for smooth mousewheel
and scrollbar navigation, folder tabs by gametype bank (Standard, GOAT H1,
Custom), cross-bank band search, and a live preview panel with gametype
artwork (ui\shell\bitmaps\game_type_grafix), bank/team metadata, and rules. */

#define HOST_GT_SEARCH_LENGTH 32
#define HOST_GT_SEARCH_ROWS (MAXIMUM_GAMETYPES + NUMBER_OF_GAMETYPE_BANKS + 4)

struct host_gt_search_row
{
	short bank;
	/* NONE for a bank heading; else index into multiplayer.gametypes[] */
	short gametype_index;
};

static struct
{
	/* opened from host_server_setup's GAMETYPE row (or Lobby's MODE choice):
	selecting a gametype returns straight back */
	boolean picker;
	boolean picker_from_lobby;
	short bank;
	short first;
	short chosen;
	short shown;
	boolean refocus;
	boolean refocus_center;
	short refocus_target;
	char search[HOST_GT_SEARCH_LENGTH];
	char search_built[HOST_GT_SEARCH_LENGTH];
	short search_count;
	short search_matches;
	struct host_gt_search_row search_rows[HOST_GT_SEARCH_ROWS];
} host_gt;

static struct menu_scroll host_gt_scroll;

static boolean host_lobby_open_gametype_picker(struct widget_instance *widget, struct event_record *event,
	boolean *deleted)
{
	host_gt.picker = TRUE;
	host_gt.picker_from_lobby = TRUE;
	ui_play_audio_feedback_sound(SOUND_FORWARD);
	return menu_tags_open(widget, event, HOST_MAP_GAMETYPE_SCREEN, deleted);
}
static short host_gt_scroll_told = NONE;
static float host_gt_scroll_pointer_was = -1.0f;

static char const *host_gt_tab_id(short bank)
{
	switch (bank)
	{
	case GAMETYPE_BANK_OPENCE: return "goath1";
	case GAMETYPE_BANK_CUSTOM: return "custom";
	default: return "standard";
	}
}

static char const *host_gt_bank_heading(short bank)
{
	switch (bank)
	{
	case GAMETYPE_BANK_OPENCE: return "GOAT H1";
	case GAMETYPE_BANK_CUSTOM: return "CUSTOM";
	default: return "STANDARD";
	}
}

static boolean host_gt_has_custom(void)
{
	short index;

	for (index = 0; index < multiplayer.gametype_count; index++)
	{
		if (gametype_bank(multiplayer.gametypes[index]) == GAMETYPE_BANK_CUSTOM)
			return TRUE;
	}
	return FALSE;
}

static boolean host_gt_searching(void)
{
	return host_gt.search[0] != 0;
}

static short host_gt_row_count(void)
{
	return host_gt_searching() ? host_gt.search_count : multiplayer.bank_count;
}

static boolean host_gt_is_heading(short index)
{
	if (!host_gt_searching())
		return FALSE;
	return index >= 0 && index < host_gt.search_count && host_gt.search_rows[index].gametype_index == NONE;
}

static int host_gt_scroll_takes(void *data, short index)
{
	(void)data;
	return index >= 0 && index < host_gt_row_count() && !host_gt_is_heading(index);
}

static short host_gt_first_selectable(void)
{
	short count = host_gt_row_count();
	short row;

	for (row = 0; row < count; row++)
	{
		if (!host_gt_is_heading(row))
			return row;
	}
	return 0;
}

static long host_gt_profile_at(short index, short *out_bank)
{
	if (index < 0 || index >= host_gt_row_count() || host_gt_is_heading(index))
		return NONE;
	if (host_gt_searching())
	{
		short gt_idx = host_gt.search_rows[index].gametype_index;

		if (gt_idx < 0 || gt_idx >= multiplayer.gametype_count)
			return NONE;
		if (out_bank)
			*out_bank = host_gt.search_rows[index].bank;
		return multiplayer.gametypes[gt_idx];
	}
	if (index < 0 || index >= multiplayer.bank_count)
		return NONE;
	if (out_bank)
		*out_bank = host_gt.bank;
	return multiplayer.gametypes[multiplayer.bank[index]];
}

static void host_gt_search_rebuild(void)
{
	short bank, index;

	snprintf(host_gt.search_built, sizeof(host_gt.search_built), "%s", host_gt.search);
	host_gt.search_count = 0;
	host_gt.search_matches = 0;
	if (!host_gt.search[0])
		return;
	for (bank = 0; bank < NUMBER_OF_GAMETYPE_BANKS; bank++)
	{
		short heading_at = NONE;

		for (index = 0; index < multiplayer.gametype_count; index++)
		{
			long profile_index = multiplayer.gametypes[index];
			wchar_t name_wide[ROW_TEXT_LENGTH];
			wchar_t rules_wide[ROW_TEXT_LENGTH * 2];
			char name_utf8[128];
			char rules_utf8[256];

			if (gametype_bank(profile_index) != bank)
				continue;
			gametype_display_name(profile_index, name_wide);
			gametype_rules_text(profile_index, rules_wide, NUMBEROF(rules_wide));
			host_map_wide_to_utf8(name_wide, name_utf8, sizeof(name_utf8), FALSE);
			host_map_wide_to_utf8(rules_wide, rules_utf8, sizeof(rules_utf8), FALSE);
			if (!host_map_matches_query(host_gt.search, name_utf8, rules_utf8))
				continue;
			if (heading_at == NONE)
			{
				if (host_gt.search_count + 2 > HOST_GT_SEARCH_ROWS)
					return;
				heading_at = host_gt.search_count++;
				host_gt.search_rows[heading_at].bank = bank;
				host_gt.search_rows[heading_at].gametype_index = NONE;
			}
			if (host_gt.search_count >= HOST_GT_SEARCH_ROWS)
				return;
			host_gt.search_rows[host_gt.search_count].bank = bank;
			host_gt.search_rows[host_gt.search_count].gametype_index = index;
			host_gt.search_count++;
			host_gt.search_matches++;
		}
	}
}

static void host_gt_scroll_frame(struct menu_table_view *view)
{
	short count = host_gt_row_count();
	short shown = view->shown;
	short focus;
	boolean take = view->focused != NONE || host_gt.refocus;

	if (host_gt_scroll.step != view->step)
		menu_scroll_init(&host_gt_scroll, count, view->step, view->window);
	else
		menu_scroll_resize(&host_gt_scroll, count, view->window);
	host_gt_scroll.takes = host_gt_scroll_takes;
	host_gt_scroll.takes_data = NULL;
	if (host_gt.refocus)
	{
		short target = host_gt.refocus_target;
		short fit = (short)MAX(1, (short)(view->window / view->step));

		host_gt.refocus = FALSE;
		if (count > 0)
		{
			target = (short)PIN(target, 0, count - 1);
			if (!host_gt_scroll_takes(NULL, target))
				target = host_gt_first_selectable();
			host_gt_scroll.chosen = target;
			if (host_gt.refocus_center)
				menu_scroll_to(&host_gt_scroll, (float)MAX(0, target - fit / 2) * host_gt_scroll.step);
			else
				menu_scroll_to(&host_gt_scroll, 0.0f);
			menu_scroll_reveal(&host_gt_scroll, target);
			host_gt_scroll.offset = host_gt_scroll.target;
		}
		else
		{
			host_gt_scroll.chosen = MENU_SCROLL_NONE;
			host_gt_scroll.offset = host_gt_scroll.target = 0.0f;
		}
		host_gt.refocus_center = FALSE;
		host_gt_scroll_told = NONE;
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count && host_gt_scroll_takes(NULL, view->want))
	{
		take = TRUE;
		menu_scroll_device(&host_gt_scroll);
		host_gt_scroll.chosen = view->want;
		menu_scroll_reveal(&host_gt_scroll, view->want);
	}
	else if (view->focused != NONE && (short)(host_gt.first + view->focused) != host_gt_scroll_told &&
		host_gt_scroll_takes(NULL, (short)(host_gt.first + view->focused)))
	{
		host_gt_scroll.chosen = (short)(host_gt.first + view->focused);
	}
	menu_scroll_tick(&host_gt_scroll, view->elapsed, !config_boolean("display.menu_smooth_scroll"));
	host_gt_scroll.pointer_active = view->pointer >= 0.0f;
	if (host_gt_scroll.pointer_active)
	{
		short was = host_gt_scroll.chosen;

		host_gt_scroll.pointer_y = view->pointer;
		menu_scroll_after_scroll(&host_gt_scroll, host_gt_scroll_takes, NULL);
		if (host_gt_scroll.entered != MENU_SCROLL_NONE && view->pointer != host_gt_scroll_pointer_was)
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		host_gt_scroll.entered = MENU_SCROLL_NONE;
		if (host_gt_scroll.chosen != was && host_gt_scroll.chosen == host_gt_scroll.hover &&
			view->pointer != host_gt_scroll_pointer_was)
		{
			menu_scroll_reveal(&host_gt_scroll, host_gt_scroll.chosen);
		}
	}
	host_gt_scroll_pointer_was = view->pointer;
	if (count && (host_gt_scroll.chosen == MENU_SCROLL_NONE || !host_gt_scroll_takes(NULL, host_gt_scroll.chosen)))
		menu_scroll_step(&host_gt_scroll, 1, host_gt_scroll_takes, NULL);
	host_gt.first = menu_scroll_first(&host_gt_scroll);
	host_gt.chosen = count ?
		(short)PIN(host_gt_scroll.chosen != MENU_SCROLL_NONE ? host_gt_scroll.chosen : 0, 0, count - 1) : 0;
	host_gt.shown = shown;
	if (!host_gt_searching())
		multiplayer.gametype_chosen = host_gt.chosen;
	focus = (short)PIN(host_gt.chosen - host_gt.first, 0, MAX(0, shown - 1));
	host_gt_scroll_told = (short)(host_gt.first + focus);
	if (take && count > 0)
		view->focus = focus;
	view->count = count;
	view->first = host_gt.first;
	view->chosen = count ? host_gt.chosen : NONE;
	view->shift = menu_scroll_shift(&host_gt_scroll);
	view->offset = host_gt_scroll.offset;
	view->content = host_gt_scroll.content;
}

static int host_gt_scroll_step(short vertical)
{
	if (host_gt_scroll.step <= 0.0f)
		return FALSE;
	menu_scroll_device(&host_gt_scroll);
	menu_scroll_step(&host_gt_scroll, vertical, host_gt_scroll_takes, NULL);
	return TRUE;
}

static void host_gt_scroll_wheel(float notches)
{
	if (host_gt_scroll.step > 0.0f)
		menu_scroll_wheel(&host_gt_scroll, notches, 1.0f);
}

static void host_gt_scroll_to(float offset)
{
	if (host_gt_scroll.step <= 0.0f)
		return;
	menu_scroll_to(&host_gt_scroll, offset);
	host_gt_scroll.offset = host_gt_scroll.target;
}

static void host_gt_opened(void)
{
	void *server = global_network_game_server_get();
	short last = 0, index;
	short initial_bank, initial_row = 0;

	if (server)
		network_game_server_pause_countdown(server, TRUE);
	multiplayer.gametype_count = ui_widget_port_gametypes(multiplayer.gametypes, MAXIMUM_GAMETYPES, &last);
	initial_bank = multiplayer.gametype_count ? gametype_bank(multiplayer.gametypes[last]) : GAMETYPE_BANK_STANDARD;
	gametype_bank_read(initial_bank);
	for (index = 0; index < multiplayer.bank_count; index++)
	{
		if (multiplayer.bank[index] == last)
		{
			initial_row = index;
			break;
		}
	}
	multiplayer.gametype_chosen = initial_row;
	host_gt.bank = multiplayer.bank_shown;
	host_gt.search[0] = 0;
	host_gt.search_built[0] = 0;
	host_gt.search_count = 0;
	host_gt.search_matches = 0;
	host_gt.refocus = TRUE;
	host_gt.refocus_center = TRUE;
	host_gt.refocus_target = initial_row;
}

static void host_gt_update(struct menu_table_view *view)
{
	short shown = view->shown;
	short focused = view->focused;
	short count;

	if (host_gt_searching() && strcmp(host_gt.search, host_gt.search_built))
		host_gt_search_rebuild();
	if (view->step > 0.0f)
	{
		host_gt_scroll_frame(view);
		return;
	}
	count = host_gt_row_count();
	host_gt.shown = shown;
	if (host_gt.refocus && shown > 0)
	{
		short target = count ? (short)PIN(host_gt.refocus_target, 0, count - 1) : 0;

		host_gt.refocus = FALSE;
		if (count && !host_gt_scroll_takes(NULL, target))
			target = host_gt_first_selectable();
		host_gt.chosen = target;
		host_gt.first = host_gt.refocus_center ?
			(short)PIN(target - shown / 2, 0, MAX(0, count - shown)) :
			(short)PIN(target, 0, MAX(0, count - shown));
		host_gt.refocus_center = FALSE;
		if (count > 0)
		{
			focused = (short)(host_gt.chosen - host_gt.first);
			view->focus = focused;
		}
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count && shown > 0)
	{
		host_gt.first = (short)PIN(host_gt.first, view->want - shown + 1, view->want);
		focused = (short)(view->want - host_gt.first);
		view->focus = focused;
	}
	if (focused != NONE && focused == shown - 1 && host_gt.first + shown < count && list_scrolls_at_end())
	{
		host_gt.first++;
		view->focus = --focused;
	}
	else if (focused == 0 && host_gt.first > 0 && list_scrolls_at_end())
	{
		host_gt.first--;
		view->focus = ++focused;
	}
	host_gt.first = (short)PIN(host_gt.first, 0, MAX(0, count - shown));
	if (focused != NONE && !view->hover && host_gt_is_heading((short)(host_gt.first + focused)))
	{
		short step = (short)(host_gt.first + focused) < host_gt.chosen ? -1 : 1;
		short next = (short)(host_gt.first + focused + step);

		if (next >= 0 && next < count && !host_gt_is_heading(next))
		{
			host_gt.first = (short)PIN(host_gt.first, next - shown + 1, next);
			focused = (short)(next - host_gt.first);
			view->focus = focused;
		}
	}
	if (focused != NONE && host_gt.first + focused < count && !host_gt_is_heading((short)(host_gt.first + focused)))
		host_gt.chosen = (short)(host_gt.first + focused);
	host_gt.chosen = count ? (short)PIN(host_gt.chosen, 0, count - 1) : 0;
	if (count && host_gt_is_heading(host_gt.chosen))
		host_gt.chosen = host_gt_first_selectable();
	if (!host_gt_searching())
		multiplayer.gametype_chosen = host_gt.chosen;
	view->count = count;
	view->first = host_gt.first;
	view->chosen = count ? host_gt.chosen : NONE;
}

static int host_gt_heading(short index, unsigned short *words, short size)
{
	if (!host_gt_is_heading(index))
		return FALSE;
	halo_menus_utf16(host_gt_bank_heading(host_gt.search_rows[index].bank), words, size);
	return TRUE;
}

static void host_gt_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	long profile_index = host_gt_profile_at(index, NULL);

	(void)focused;
	if (profile_index == NONE)
		return;
	if (!strcmp(column, "name"))
	{
		wchar_t text[ROW_TEXT_LENGTH];

		gametype_display_name(profile_index, text);
		ustrncpy((wchar_t *)cell->text, text, MENU_TABLE_TEXT_LENGTH - 1);
		cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
	}
	else if (!strcmp(column, "info"))
	{
		struct game_variant variant;
		struct game_variant_options options;

		if (playlist_profile_get(profile_index, &variant))
		{
			wchar_t const *kind;
			long engine;

			if (!playlist_profile_get_options(profile_index, &options))
				game_variant_options_default(&variant, &options);
			engine = PIN(variant.game_engine_index, 0, 5);
			kind = game_modes_variant_kind_name(&variant, &options);
			if (!kind)
				kind = engine_names[engine];
			ustrncpy((wchar_t *)cell->text, kind, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
	}
}

struct menu_table_source const pc_menu_host_gt_source =
{
	host_gt_update, host_gt_heading, host_gt_cell, host_gt_opened, NULL,
	host_gt_scroll_step, host_gt_scroll_wheel, host_gt_scroll_to, NULL, NULL
};

int pc_menu_host_gt_value(char const *name, char *value, unsigned long size)
{
	short bank = GAMETYPE_BANK_STANDARD;
	long profile_index;

	if (!value || !size)
		return 0;
	value[0] = 0;
	if (!strcmp(name, "host_gt.count"))
	{
		short count = host_gt_searching() ? host_gt.search_matches : multiplayer.bank_count;

		if (host_gt_searching())
			snprintf(value, size, "%d %s", (int)count, count == 1 ? "MATCH" : "MATCHES");
		else
			snprintf(value, size, "%d %s", (int)count, count == 1 ? "GAMETYPE" : "GAMETYPES");
		return 1;
	}
	if (!strcmp(name, "host_gt.search"))
	{
		snprintf(value, size, "%s", host_gt.search);
		return value[0] != 0;
	}
	if (!strcmp(name, "host_gt.searched"))
		return host_gt_searching() ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_gt.tab"))
	{
		snprintf(value, size, "%s", host_gt_tab_id(host_gt.bank));
		return 1;
	}
	if (!strcmp(name, "host_gt.has_custom"))
		return host_gt_has_custom() ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_gt.empty"))
	{
		snprintf(value, size, "%s", host_gt_searching() ?
			"No gametypes match your search." : "No gametypes in this category.");
		return 1;
	}

	profile_index = host_gt_profile_at(host_gt.chosen, &bank);
	if (!strcmp(name, "host_gt.can_select"))
		return profile_index != NONE ? (snprintf(value, size, "1"), 1) : 0;
	if (profile_index == NONE)
		return 0;

	if (!strcmp(name, "host_gt.picture"))
	{
		struct game_variant variant;
		short frame = _gametype_picture_unknown;

		if (playlist_profile_get(profile_index, &variant))
			frame = gametype_picture_frame(variant.game_engine_index);
		snprintf(value, size, "%d", (int)frame);
		return 1;
	}
	if (!strcmp(name, "host_gt.panel.name"))
	{
		wchar_t wide[ROW_TEXT_LENGTH];

		gametype_display_name(profile_index, wide);
		host_map_wide_to_utf8(wide, value, size, FALSE);
		return value[0] != 0;
	}
	if (!strcmp(name, "host_gt.panel.meta"))
	{
		struct game_variant variant;
		struct game_variant_options options;
		char const *team_text = "FREE FOR ALL";

		if (playlist_profile_get(profile_index, &variant))
		{
			if (!playlist_profile_get_options(profile_index, &options))
				game_variant_options_default(&variant, &options);
			if (game_modes_variant_mode(&variant, &options) == _game_mode_royale)
				team_text = "SQUADS OF TWO";
			else if (game_modes_variant_mode(&variant, &options) == _game_mode_glassed)
				team_text = gametype_glassed_squads_text(options.glassed_squad);
			else if (variant.universal_variant.teams)
				team_text = "TEAMS";
		}
		snprintf(value, size, "%s \xC2\xB7 %s", host_gt_bank_heading(bank), team_text);
		return 1;
	}
	if (!strcmp(name, "host_gt.panel.rules"))
	{
		wchar_t wide[ROW_TEXT_LENGTH * 2];

		gametype_rules_text(profile_index, wide, NUMBEROF(wide));
		host_map_wide_to_utf8(wide, value, size, TRUE);
		return value[0] != 0;
	}
	return 0;
}

void pc_menu_host_gt_search_set(char const *text)
{
	char cleaned[HOST_GT_SEARCH_LENGTH];

	snprintf(cleaned, sizeof(cleaned), "%s", text ? text : "");
	if (!strcmp(host_gt.search, cleaned))
		return;
	snprintf(host_gt.search, sizeof(host_gt.search), "%s", cleaned);
	host_gt_search_rebuild();
	host_gt.refocus = TRUE;
	host_gt.refocus_center = FALSE;
	host_gt.refocus_target = host_gt_first_selectable();
}

static short host_gt_action_index(short row)
{
	if (row == NONE)
		return host_gt.chosen;
	if (!ui_widget_port_hover_focused() && !ui_widget_port_touch_menus() &&
		(host_gt.chosen < host_gt.first || host_gt.chosen >= host_gt.first + host_gt.shown))
	{
		return host_gt.chosen;
	}
	return (short)(host_gt.first + row);
}

static boolean host_gt_switch_tab(short bank)
{
	if (bank == GAMETYPE_BANK_CUSTOM && !host_gt_has_custom())
		return FALSE;
	if (host_gt.search[0])
	{
		host_gt.search[0] = 0;
		host_gt.search_built[0] = 0;
		host_gt.search_count = 0;
		host_gt.search_matches = 0;
		host_gt.refocus = TRUE;
	}
	if (host_gt.bank != bank)
	{
		gametype_bank_read(bank);
		host_gt.bank = multiplayer.bank_shown;
		host_gt.refocus = TRUE;
		host_gt.refocus_center = FALSE;
		host_gt.refocus_target = 0;
	}
	return TRUE;
}

int pc_menu_host_gt_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted)
{
	boolean widget_deleted = FALSE;

	*deleted = FALSE;
	if (!strncmp(name, "host_gt tab ", 12))
	{
		char const *id = name + 12;

		if (!strcmp(id, "standard")) return host_gt_switch_tab(GAMETYPE_BANK_STANDARD);
		if (!strcmp(id, "goath1")) return host_gt_switch_tab(GAMETYPE_BANK_OPENCE);
		if (!strcmp(id, "custom")) return host_gt_switch_tab(GAMETYPE_BANK_CUSTOM);
		return FALSE;
	}
	if (!strcmp(name, "host_gt back"))
	{
		if (pc_menu_text_field_editing(NULL))
		{
			pc_menu_text_field_end(FALSE);
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		if (host_gt.search[0])
		{
			host_gt.search[0] = 0;
			host_gt.search_built[0] = 0;
			host_gt.search_count = 0;
			host_gt.search_matches = 0;
			host_gt.refocus = TRUE;
			host_gt.refocus_center = FALSE;
			host_gt.refocus_target = 0;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		host_gt.picker = FALSE;
		host_gt.picker_from_lobby = FALSE;
		menu_tags_back(widget, event, &widget_deleted);
		*deleted = widget_deleted;
		return TRUE;
	}
	if (!strcmp(name, "host_gt select"))
	{
		short index = host_gt_action_index(row);
		long profile_index = host_gt_profile_at(index, NULL);

		if (profile_index == NONE)
			return campaign_fail();
		gametype_setup_end();
		if (!ui_widget_port_gametype_choose(profile_index))
			return campaign_fail();
		if (host_gt.picker)
		{
			boolean from_lobby = host_gt.picker_from_lobby;

			host_gt.picker = FALSE;
			host_gt.picker_from_lobby = FALSE;
			if (!from_lobby)
				host_setup_picker_returned_gametype();
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			menu_tags_back(widget, event, &widget_deleted);
		}
		else
			menu_tags_open(widget, event, HOST_MAP_SERVER_SETUP_SCREEN, &widget_deleted);
		*deleted = widget_deleted;
		return TRUE;
	}
	return FALSE;
}
