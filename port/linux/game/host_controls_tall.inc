/* ---------- Host controls tall screen (screens/host_controls.xml,
docs/menu_screens.md): in place of host_controls_screen under the new menu
engine. Included by menu_functions.c after host_server_setup_menu.inc (which
follows host_controls_menu.inc, so every host_* domain helper and host_menu
state is directly available).

Uses menu_scroll.c (<table style="plate" scroll="pixel">) for smooth mousewheel
and scrollbar navigation across all 6 folder tabs (PLAYERS, GAME with RULES
sub-view, MAPS, PLAYLIST, BANS, BOTS) and 4 dynamic right-panel action buttons. */

enum
{
	HOST_CTRL_KB_NONE = 0,
	HOST_CTRL_KB_ANNOUNCE,
	HOST_CTRL_KB_PASSWORD,
	HOST_CTRL_KB_REASON,
	HOST_CTRL_KB_SAVE_RULE
};

static struct
{
	short first;
	short chosen;
	short shown;
	boolean refocus;
	boolean refocus_center;
	short refocus_target;
	short button_count;
	short editing_tab;
	short editing_id;
	short kb_kind;
	wchar_t kb_text[HOST_CONTROLS_ANNOUNCE_LENGTH + 1];
} host_ctrl;

static struct menu_scroll host_ctrl_scroll;
static short host_ctrl_scroll_told = NONE;
static float host_ctrl_scroll_pointer_was = -1.0f;

static char const *host_ctrl_tab_id(short tab)
{
	switch (tab)
	{
	case _host_tab_players: return "players";
	case _host_tab_game:
	case _host_tab_rules: return "game";
	case _host_tab_maps: return "maps";
	case _host_tab_playlist: return "playlist";
	case _host_tab_bans: return "bans";
	case _host_tab_bots: return "bots";
	default: return "players";
	}
}

static void host_ctrl_keyboard_closed(boolean kept, wchar_t const *text, void *context)
{
	char typed[HOST_CONTROLS_ANNOUNCE_LENGTH + 1];
	short kind = host_ctrl.kb_kind;

	(void)context;
	host_ctrl.kb_kind = HOST_CTRL_KB_NONE;
	if (!kept || !text)
		return;
	wide_to_text(text, typed, (short)sizeof(typed));
	switch (kind)
	{
	case HOST_CTRL_KB_ANNOUNCE: host_announce_done(typed); break;
	case HOST_CTRL_KB_PASSWORD: host_password_done(typed); break;
	case HOST_CTRL_KB_REASON: host_reason_done(typed); break;
	case HOST_CTRL_KB_SAVE_RULE: host_rules_save_done(typed); break;
	default: break;
	}
}

static boolean host_ctrl_keyboard_launch(short kind, char const *initial, short maximum, wchar_t const *title,
	wchar_t const *caption, boolean masked)
{
	struct keyboard_request request;
	short i;

	if (!keyboard_new() || halo_keyboard_prompts() || ui_widget_port_touch_menus() || keyboard_active())
		return FALSE;
	for (i = 0; initial && initial[i] && i < maximum && i < (short)(NUMBEROF(host_ctrl.kb_text) - 1); i++)
		host_ctrl.kb_text[i] = (wchar_t)(unsigned char)initial[i];
	host_ctrl.kb_text[i] = 0;
	memset(&request, 0, sizeof(request));
	request.kind = KEYBOARD_FIELD;
	request.local_player = NONE;
	request.controller = NONE;
	request.text = host_ctrl.kb_text;
	request.maximum = maximum;
	request.title = title;
	request.caption = caption;
	request.masked = masked;
	request.closed = host_ctrl_keyboard_closed;
	host_ctrl.kb_kind = kind;
	if (!keyboard_open(&request))
	{
		host_ctrl.kb_kind = HOST_CTRL_KB_NONE;
		return FALSE;
	}
	return TRUE;
}

static int host_ctrl_scroll_takes(void *data, short index)
{
	(void)data;
	return index >= 0 && index < host_entry_count();
}

static void host_ctrl_buttons_refresh(void)
{
	short chosen = host_chosen_entry();
	struct host_controls_player const *player =
		host_menu.tab == _host_tab_players && chosen != NONE ? &host_menu.players[chosen] : NULL;
	short shown = host_buttons_of(player, chosen, host_menu.buttons);
	short i;

	for (i = shown; i < HOST_CONTROLS_ACTIONS; i++)
		host_menu.buttons[i] = NONE;
	host_ctrl.button_count = shown;
}

static short host_ctrl_slot_action(short slot)
{
	short shown = host_ctrl.button_count;
	short first_slot = (short)(HOST_CONTROLS_ACTIONS - shown);

	if (slot < first_slot || slot >= HOST_CONTROLS_ACTIONS)
		return NONE;
	return host_menu.buttons[slot - first_slot];
}

static void host_ctrl_sync_state(void)
{
	long opening_player;
	short opening_tab;
	boolean ok;
	char said[NETWORK_ADMIN_RESULT_SIZE];

	if (network_admin_take_result(&ok, said, sizeof(said)) && !ok)
		host_notice_text(said);
	/* Keep host_controls.screen_time fresh every frame and honour scoreboard/console openings */
	if (network_host_controls_take_opening(&opening_player, &opening_tab))
	{
		host_tab_set(opening_tab);
		host_player_choose(NULL);
		host_menu.chosen_player = opening_player;
		host_menu.focus_chosen = opening_player != NONE;
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_center = opening_player != NONE;
		host_ctrl.refocus_target = 0;
	}
	if (host_menu.tab == _host_tab_bots && !network_host_controls_bots_tab())
	{
		host_tab_set(_host_tab_players);
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = 0;
	}
	if (host_menu.tab == _host_tab_rules && !network_host_rules_available())
	{
		host_tab_set(_host_tab_game);
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = 0;
	}
	host_entries_read();
	if (host_menu.tab == _host_tab_players && !host_chosen_player() &&
		(host_menu.choosing != NONE || host_menu.reason[0]))
	{
		if (text_field_editing(NULL))
			text_field_end(FALSE);
		host_menu.choosing = NONE;
		host_menu.reason[0] = 0;
	}
	if (!text_field_editing(NULL))
	{
		host_ctrl.editing_tab = NONE;
		host_ctrl.editing_id = NONE;
	}
	if (host_menu.focus_chosen)
	{
		short chosen = host_chosen_entry();

		if (chosen != NONE)
		{
			host_ctrl.refocus = TRUE;
			host_ctrl.refocus_center = TRUE;
			host_ctrl.refocus_target = chosen;
			host_menu.focus_chosen = FALSE;
			host_menu.focus_first = FALSE;
		}
	}
	else if (host_menu.focus_first)
	{
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_center = FALSE;
		host_ctrl.refocus_target = 0;
		host_menu.focus_first = FALSE;
	}
}

static void host_ctrl_scroll_frame(struct menu_table_view *view)
{
	short count = host_entry_count();
	short shown = view->shown;
	short focus;
	boolean take = view->focused != NONE || host_ctrl.refocus;

	if (host_ctrl_scroll.step != view->step)
		menu_scroll_init(&host_ctrl_scroll, count, view->step, view->window);
	else
		menu_scroll_resize(&host_ctrl_scroll, count, view->window);
	host_ctrl_scroll.takes = host_ctrl_scroll_takes;
	host_ctrl_scroll.takes_data = NULL;
	if (host_ctrl.refocus)
	{
		short target = host_ctrl.refocus_target;
		short fit = (short)MAX(1, (short)(view->window / view->step));

		host_ctrl.refocus = FALSE;
		if (count > 0)
		{
			target = (short)PIN(target, 0, count - 1);
			host_ctrl_scroll.chosen = target;
			if (host_ctrl.refocus_center)
				menu_scroll_to(&host_ctrl_scroll, (float)MAX(0, target - fit / 2) * host_ctrl_scroll.step);
			else
				menu_scroll_to(&host_ctrl_scroll, 0.0f);
			menu_scroll_reveal(&host_ctrl_scroll, target);
			host_ctrl_scroll.offset = host_ctrl_scroll.target;
		}
		else
		{
			host_ctrl_scroll.chosen = MENU_SCROLL_NONE;
			host_ctrl_scroll.offset = host_ctrl_scroll.target = 0.0f;
		}
		host_ctrl.refocus_center = FALSE;
		host_ctrl_scroll_told = NONE;
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count)
	{
		take = TRUE;
		menu_scroll_device(&host_ctrl_scroll);
		host_ctrl_scroll.chosen = view->want;
		menu_scroll_reveal(&host_ctrl_scroll, view->want);
	}
	else if (view->focused != NONE && (short)(host_ctrl.first + view->focused) != host_ctrl_scroll_told &&
		host_ctrl.first + view->focused >= 0 && host_ctrl.first + view->focused < count)
	{
		host_ctrl_scroll.chosen = (short)(host_ctrl.first + view->focused);
	}
	menu_scroll_tick(&host_ctrl_scroll, view->elapsed, !config_boolean("display.menu_smooth_scroll"));
	host_ctrl_scroll.pointer_active = view->pointer >= 0.0f && !text_field_editing(NULL);
	if (host_ctrl_scroll.pointer_active)
	{
		short was = host_ctrl_scroll.chosen;

		host_ctrl_scroll.pointer_y = view->pointer;
		menu_scroll_after_scroll(&host_ctrl_scroll, host_ctrl_scroll_takes, NULL);
		if (host_ctrl_scroll.entered != MENU_SCROLL_NONE && view->pointer != host_ctrl_scroll_pointer_was)
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		host_ctrl_scroll.entered = MENU_SCROLL_NONE;
		if (host_ctrl_scroll.chosen != was && host_ctrl_scroll.chosen == host_ctrl_scroll.hover &&
			view->pointer != host_ctrl_scroll_pointer_was)
		{
			menu_scroll_reveal(&host_ctrl_scroll, host_ctrl_scroll.chosen);
		}
	}
	host_ctrl_scroll_pointer_was = view->pointer;
	if (count && (host_ctrl_scroll.chosen == MENU_SCROLL_NONE || host_ctrl_scroll.chosen >= count))
		host_ctrl_scroll.chosen = 0;
	host_ctrl.first = menu_scroll_first(&host_ctrl_scroll);
	host_ctrl.chosen = count ?
		(short)PIN(host_ctrl_scroll.chosen != MENU_SCROLL_NONE ? host_ctrl_scroll.chosen : 0, 0, count - 1) : 0;
	host_ctrl.shown = shown;
	host_menu.first = host_ctrl.first;
	if (count > 0 && (view->focused != NONE || host_chosen_entry() == NONE))
		host_choose(host_ctrl.chosen);
	host_ctrl_buttons_refresh();
	if (view->focused == NONE && host_ctrl.button_count == 0 && count > 0)
		take = TRUE;
	focus = (short)PIN(host_ctrl.chosen - host_ctrl.first, 0, MAX(0, shown - 1));
	host_ctrl_scroll_told = (short)(host_ctrl.first + focus);
	if (take && count > 0)
		view->focus = focus;
	view->count = count;
	view->first = host_ctrl.first;
	view->chosen = count ? host_ctrl.chosen : NONE;
	view->shift = menu_scroll_shift(&host_ctrl_scroll);
	view->offset = host_ctrl_scroll.offset;
	view->content = host_ctrl_scroll.content;
}

static int host_ctrl_scroll_step(short vertical)
{
	if (host_ctrl_scroll.step <= 0.0f || text_field_editing(NULL))
		return FALSE;
	menu_scroll_device(&host_ctrl_scroll);
	menu_scroll_step(&host_ctrl_scroll, vertical, host_ctrl_scroll_takes, NULL);
	return TRUE;
}

static void host_ctrl_scroll_wheel(float notches)
{
	if (host_ctrl_scroll.step > 0.0f && !text_field_editing(NULL))
		menu_scroll_wheel(&host_ctrl_scroll, notches, 1.0f);
}

static void host_ctrl_scroll_to(float offset)
{
	if (host_ctrl_scroll.step <= 0.0f || text_field_editing(NULL))
		return;
	menu_scroll_to(&host_ctrl_scroll, offset);
	host_ctrl_scroll.offset = host_ctrl_scroll.target;
}

static void host_ctrl_opened(void)
{
	long opening_player;
	short opening_tab;

	host_controls_initialize();
	host_ctrl.editing_tab = NONE;
	host_ctrl.editing_id = NONE;
	host_ctrl.kb_kind = HOST_CTRL_KB_NONE;
	host_ctrl.button_count = 0;
	if (network_host_controls_take_opening(&opening_player, &opening_tab))
	{
		host_tab_set(opening_tab);
		host_player_choose(NULL);
		host_menu.chosen_player = opening_player;
		host_menu.focus_chosen = opening_player != NONE;
	}
	host_entries_read();
	host_ctrl.refocus = TRUE;
	host_ctrl.refocus_center = host_menu.focus_chosen;
	host_ctrl.refocus_target = 0;
	if (host_menu.focus_chosen)
	{
		short chosen = host_chosen_entry();

		if (chosen != NONE)
		{
			host_ctrl.refocus_target = chosen;
			host_menu.focus_chosen = FALSE;
			host_menu.focus_first = FALSE;
		}
	}
	else
		host_menu.focus_first = FALSE;
}

static void host_ctrl_update(struct menu_table_view *view)
{
	short shown = view->shown;
	short focused = view->focused;
	short count;

	host_ctrl_sync_state();
	if (view->step > 0.0f)
	{
		host_ctrl_scroll_frame(view);
		return;
	}
	count = host_entry_count();
	host_ctrl.shown = shown;
	if (host_ctrl.refocus && shown > 0)
	{
		short target = count ? (short)PIN(host_ctrl.refocus_target, 0, count - 1) : 0;

		host_ctrl.refocus = FALSE;
		host_ctrl.chosen = target;
		host_ctrl.first = host_ctrl.refocus_center ?
			(short)PIN(target - shown / 2, 0, MAX(0, count - shown)) :
			(short)PIN(target, 0, MAX(0, count - shown));
		host_ctrl.refocus_center = FALSE;
		if (count > 0)
		{
			focused = (short)(host_ctrl.chosen - host_ctrl.first);
			view->focus = focused;
		}
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count && shown > 0)
	{
		host_ctrl.first = (short)PIN(host_ctrl.first, view->want - shown + 1, view->want);
		focused = (short)(view->want - host_ctrl.first);
		view->focus = focused;
	}
	if (!text_field_editing(NULL))
	{
		if (focused != NONE && focused == shown - 1 && host_ctrl.first + shown < count && list_scrolls_at_end())
		{
			host_ctrl.first++;
			view->focus = --focused;
		}
		else if (focused == 0 && host_ctrl.first > 0 && list_scrolls_at_end())
		{
			host_ctrl.first--;
			view->focus = ++focused;
		}
	}
	host_ctrl.first = (short)PIN(host_ctrl.first, 0, MAX(0, count - shown));
	if (focused != NONE && host_ctrl.first + focused < count)
		host_ctrl.chosen = (short)(host_ctrl.first + focused);
	host_ctrl.chosen = count ? (short)PIN(host_ctrl.chosen, 0, count - 1) : 0;
	host_menu.first = host_ctrl.first;
	if (count > 0 && (focused != NONE || host_chosen_entry() == NONE))
		host_choose(host_ctrl.chosen);
	host_ctrl_buttons_refresh();
	view->count = count;
	view->first = host_ctrl.first;
	view->chosen = count ? host_ctrl.chosen : NONE;
}

static int host_ctrl_heading(short index, unsigned short *words, short size)
{
	(void)index;
	(void)words;
	(void)size;
	return FALSE;
}

static boolean host_ctrl_game_row_is_spinner(short game_row)
{
	switch (game_row)
	{
	case _host_game_score_limit:
	case _host_game_time_limit:
	case _host_game_lock_teams:
	case _host_game_votekick:
	case _host_game_listing:
	case _host_game_maximum_players:
	case _host_game_opence:
	case _host_game_vehicle_hijack:
	case _host_game_spartan_link:
	case _host_game_lobby_text_chat:
	case _host_game_lobby_voice_chat:
	case _host_game_time_of_day:
		return TRUE;
	default:
		return FALSE;
	}
}

static void host_ctrl_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	wchar_t label[HOST_CONTROLS_TEXT_LENGTH];
	wchar_t value[HOST_CONTROLS_TEXT_LENGTH];
	wchar_t help[HOST_CONTROLS_TEXT_LENGTH];

	(void)focused;
	if (index < 0 || index >= host_entry_count())
		return;
	label[0] = value[0] = help[0] = 0;

	switch (host_menu.tab)
	{
	case _host_tab_players:
	{
		struct host_controls_player const *player = &host_menu.players[index];

		if (!strcmp(column, "name"))
		{
			ustrncpy((wchar_t *)cell->text, player->name, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
			if (player->tag != _host_controls_tag_none)
			{
				ustrncpy((wchar_t *)cell->badge, host_tag_name(player->tag), MENU_TABLE_BADGE_LENGTH - 1);
				cell->badge[MENU_TABLE_BADGE_LENGTH - 1] = 0;
			}
		}
		else if (!strcmp(column, "mid"))
		{
			if (host_game_teams() && player->team != NONE)
			{
				ustrncpy((wchar_t *)cell->text, host_team_name(player->team), MENU_TABLE_TEXT_LENGTH - 1);
				cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
				cell->color = player->team == 0 ? HOST_CONTROLS_RED : HOST_CONTROLS_BLUE;
			}
			else if (game_engine && player->player_index != NONE)
			{
				wchar_t formatted[256];

				formatted[0] = 0;
				game_engine->format_player_score(player->player_index, formatted);
				ustrncpy((wchar_t *)cell->text, formatted, MENU_TABLE_TEXT_LENGTH - 1);
				cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
			}
		}
		else if (!strcmp(column, "value"))
		{
			wchar_t score[64] = L"";
			wchar_t ping[24] = L"";

			cell->opens = MENU_TABLE_OPENS_PLAIN;
			if (host_game_teams() && game_engine && player->player_index != NONE)
			{
				wchar_t formatted[256];

				formatted[0] = 0;
				game_engine->format_player_score(player->player_index, formatted);
				ustrncpy(score, formatted, NUMBEROF(score) - 1);
				score[NUMBEROF(score) - 1] = 0;
			}
			if (player->tag != _host_controls_tag_host && player->tag != _host_controls_tag_bot)
			{
				if (player->ping == NONE)
					usnprintf(ping, NUMBEROF(ping) - 1, L"-");
				else
					usnprintf(ping, NUMBEROF(ping) - 1, L"%ld ms", MIN(player->ping, 999));
			}
			if (score[0] && ping[0])
				usnprintf((wchar_t *)cell->text, MENU_TABLE_TEXT_LENGTH - 1, L"%s \x00B7 %s", score, ping);
			else if (score[0])
				ustrncpy((wchar_t *)cell->text, score, MENU_TABLE_TEXT_LENGTH - 1);
			else if (ping[0])
				ustrncpy((wchar_t *)cell->text, ping, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		break;
	}

	case _host_tab_game:
	{
		short game_row = host_menu.game_rows[index];

		host_game_row_text(game_row, label, value, help, HOST_CONTROLS_TEXT_LENGTH);
		if (!strcmp(column, "name"))
		{
			ustrncpy((wchar_t *)cell->text, label, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		else if (!strcmp(column, "value"))
		{
			if ((game_row == _host_game_announce || game_row == _host_game_password) &&
				host_ctrl.editing_tab == _host_tab_game && host_ctrl.editing_id == game_row && text_field_editing(NULL))
			{
				cell->opens = MENU_TABLE_OPENS_PLAIN;
				cell->editing = TRUE;
				return;
			}
			if (!host_ctrl_game_row_is_spinner(game_row))
			{
				if ((game_row == _host_game_change_map || game_row == _host_game_change_rules ||
					game_row == _host_game_checkpoints) && !value[0])
				{
					cell->opens = MENU_TABLE_OPENS_PAGE;
				}
				else
					cell->opens = MENU_TABLE_OPENS_PLAIN;
			}
			ustrncpy((wchar_t *)cell->text, value, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		break;
	}

	case _host_tab_rules:
	{
		short rule = host_menu.rule_rows[index];

		network_host_rules_row(rule, label, value, help, HOST_CONTROLS_TEXT_LENGTH);
		if (!strcmp(column, "name"))
		{
			ustrncpy((wchar_t *)cell->text, label, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		else if (!strcmp(column, "value"))
		{
			if (rule == _host_rule_save)
			{
				cell->opens = MENU_TABLE_OPENS_PLAIN;
				if (host_ctrl.editing_tab == _host_tab_rules && host_ctrl.editing_id == rule && text_field_editing(NULL))
				{
					cell->editing = TRUE;
					return;
				}
			}
			ustrncpy((wchar_t *)cell->text, value, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		break;
	}

	case _host_tab_bots:
		if (index < host_menu.bot_row_count)
		{
			short bot_row = host_menu.bot_rows[index];

			network_host_controls_bot_row(bot_row, label, value, help, HOST_CONTROLS_TEXT_LENGTH);
			if (bot_row == _host_bot_row_balance && host_confirming((short)(bot_row + HOST_CONFIRM_BOT_ROW)))
				usnprintf(value, NUMBEROF(value) - 1, L"PRESS AGAIN");
			if (!strcmp(column, "name"))
			{
				ustrncpy((wchar_t *)cell->text, label, MENU_TABLE_TEXT_LENGTH - 1);
				cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
			}
			else if (!strcmp(column, "value"))
			{
				if (bot_row == _host_bot_row_balance)
					cell->opens = MENU_TABLE_OPENS_PLAIN;
				ustrncpy((wchar_t *)cell->text, value, MENU_TABLE_TEXT_LENGTH - 1);
				cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
			}
		}
		else
		{
			struct host_controls_player const *bot = &host_menu.bots[index - host_menu.bot_row_count];

			if (!strcmp(column, "name"))
			{
				ustrncpy((wchar_t *)cell->text, bot->name, MENU_TABLE_TEXT_LENGTH - 1);
				cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
				halo_menus_utf16("BOT", cell->badge, MENU_TABLE_BADGE_LENGTH);
			}
			else if (!strcmp(column, "mid"))
			{
				if (host_game_teams() && bot->team != NONE)
				{
					ustrncpy((wchar_t *)cell->text, host_team_name(bot->team), MENU_TABLE_TEXT_LENGTH - 1);
					cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
					cell->color = bot->team == 0 ? HOST_CONTROLS_RED : HOST_CONTROLS_BLUE;
				}
			}
			else if (!strcmp(column, "value"))
			{
				cell->opens = MENU_TABLE_OPENS_PLAIN;
				if (game_engine && bot->player_index != NONE)
				{
					wchar_t formatted[256];

					formatted[0] = 0;
					game_engine->format_player_score(bot->player_index, formatted);
					ustrncpy((wchar_t *)cell->text, formatted, MENU_TABLE_TEXT_LENGTH - 1);
					cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
				}
			}
		}
		break;

	case _host_tab_maps:
		if (index == 0)
		{
			if (!strcmp(column, "name"))
			{
				halo_menus_utf16(host_cooperative() ? "DIFFICULTY" : "GAMETYPE", cell->text, MENU_TABLE_TEXT_LENGTH);
			}
			else if (!strcmp(column, "value"))
			{
				if (host_cooperative())
				{
					ustrncpy((wchar_t *)cell->text, host_difficulty_name(host_difficulty()), MENU_TABLE_TEXT_LENGTH - 1);
					cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
				}
				else
				{
					host_gametype_shown(value, NUMBEROF(value));
					ustrncpy((wchar_t *)cell->text, value, MENU_TABLE_TEXT_LENGTH - 1);
					cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
				}
			}
		}
		else
		{
			struct host_game_map const *map = &host_menu.maps[index - 1];

			if (!strcmp(column, "name"))
			{
				lobby_board_map_text(map->level, label, NUMBEROF(label));
				ustrncpy((wchar_t *)cell->text, label, MENU_TABLE_TEXT_LENGTH - 1);
				cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
			}
			else if (!strcmp(column, "mid"))
			{
				if (host_map_current(map))
					halo_menus_utf16("PLAYING", cell->text, MENU_TABLE_TEXT_LENGTH);
			}
			else if (!strcmp(column, "value"))
			{
				cell->opens = MENU_TABLE_OPENS_PLAIN;
				if (map->custom)
					halo_menus_utf16("CUSTOM", cell->text, MENU_TABLE_TEXT_LENGTH);
			}
		}
		break;

	case _host_tab_playlist:
	{
		struct server_rotation const *playlist = host_playlist();
		short entry_idx = host_playlist_entry(index);
		struct server_entry change;
		struct server_entry const *shown_entry;
		long next = network_host_game_playlist_after(playlist, host_playlist_index());
		wchar_t text[HOST_CONTROLS_TEXT_LENGTH];
		wchar_t *dot;

		if (entry_idx == HOST_PLAYLIST_CHANGE && host_cooperative())
		{
			char level[HOST_GAME_MAP_SIZE];
			short difficulty;
			boolean now;

			if (network_host_game_cooperative_next(level, sizeof(level), &difficulty, &now))
			{
				if (!strcmp(column, "name"))
				{
					lobby_board_map_text(level, text, NUMBEROF(text));
					usnprintf((wchar_t *)cell->text, MENU_TABLE_TEXT_LENGTH - 1, L"NEXT: %s", text);
					cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
				}
				else if (!strcmp(column, "value"))
				{
					cell->opens = MENU_TABLE_OPENS_PLAIN;
					ustrncpy((wchar_t *)cell->text, host_difficulty_name(difficulty), MENU_TABLE_TEXT_LENGTH - 1);
					cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
				}
			}
			break;
		}
		if (entry_idx == HOST_PLAYLIST_CHANGE)
		{
			boolean now;

			network_host_game_next(&change, &now);
			shown_entry = &change;
		}
		else
			shown_entry = &playlist->entries[entry_idx];
		network_host_game_entry_shown(shown_entry, text, NUMBEROF(text));
		dot = text;
		while (*dot && *dot != 0x00B7)
			dot++;
		if (*dot)
		{
			ustrncpy(value, dot[1] ? dot + 2 : dot + 1, NUMBEROF(value) - 1);
			value[NUMBEROF(value) - 1] = 0;
			if (dot > text)
				dot[-1] = 0;
			else
				*dot = 0;
		}
		if (!strcmp(column, "name"))
		{
			if (entry_idx == HOST_PLAYLIST_CHANGE)
				usnprintf((wchar_t *)cell->text, MENU_TABLE_TEXT_LENGTH - 1, L"NEXT: %s", text);
			else
				usnprintf((wchar_t *)cell->text, MENU_TABLE_TEXT_LENGTH - 1, L"%d. %s", (int)(entry_idx + 1), text);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		else if (!strcmp(column, "mid"))
		{
			if (entry_idx != HOST_PLAYLIST_CHANGE && shown_entry->rejected[0])
				halo_menus_utf16("UNAVAILABLE", cell->text, MENU_TABLE_TEXT_LENGTH);
			else if (entry_idx != HOST_PLAYLIST_CHANGE && entry_idx == next && !host_change_asked(&change))
				halo_menus_utf16("NEXT", cell->text, MENU_TABLE_TEXT_LENGTH);
		}
		else if (!strcmp(column, "value"))
		{
			cell->opens = MENU_TABLE_OPENS_PLAIN;
			ustrncpy((wchar_t *)cell->text, value, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		break;
	}

	default:
	{
		struct host_controls_ban const *ban = &host_menu.bans[index];

		if (!strcmp(column, "name"))
		{
			text_to_wide(ban->players[0] ? ban->players : ban->address, label, HOST_CONTROLS_TEXT_LENGTH);
			ustrncpy((wchar_t *)cell->text, label, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		else if (!strcmp(column, "value"))
		{
			cell->opens = MENU_TABLE_OPENS_PLAIN;
			text_to_wide(ban->when, value, HOST_CONTROLS_TEXT_LENGTH);
			ustrncpy((wchar_t *)cell->text, value, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		break;
	}
	}
}

struct menu_table_source const pc_menu_host_ctrl_source =
{
	host_ctrl_update, host_ctrl_heading, host_ctrl_cell, host_ctrl_opened, NULL,
	host_ctrl_scroll_step, host_ctrl_scroll_wheel, host_ctrl_scroll_to, NULL, NULL
};

/* Compute the right panel's title, subtitle (where), and status/notice text */
static void host_ctrl_panel_texts(wchar_t *title, wchar_t *where, wchar_t *status, short size)
{
	short chosen = host_chosen_entry();
	boolean notice = host_menu.notice_time && system_milliseconds() - host_menu.notice_time < HOST_CONTROLS_NOTICE_TIME;
	boolean lobby = host_lobby();

	title[0] = where[0] = status[0] = 0;
	switch (host_menu.tab)
	{
	case _host_tab_players:
	{
		struct host_controls_player const *player = chosen != NONE ? &host_menu.players[chosen] : NULL;

		if (!player)
		{
			usnprintf(title, size - 1, L"Players");
			usnprintf(status, size - 1, L"Choose a player to kick, ban, move or mute them.");
			break;
		}
		ustrncpy(title, player->name, size - 1);
		title[size - 1] = 0;
		if (player->tag == _host_controls_tag_host)
			usnprintf(where, size - 1, L"Your player");
		else if (player->tag == _host_controls_tag_bot)
			usnprintf(where, size - 1, L"A bot");
		else if (player->ping != NONE)
		{
			usnprintf(where, size - 1, L"%s%ld ms", player->tag == _host_controls_tag_opence ?
				L"OpenCE \x00B7 " : player->tag == _host_controls_tag_openh1 ? L"GOAT H1 \x00B7 " : L"",
				player->ping);
		}
		else if (player->tag == _host_controls_tag_opence || player->tag == _host_controls_tag_openh1)
			usnprintf(where, size - 1, player->tag == _host_controls_tag_opence ? L"OpenCE" : L"GOAT H1");
		if (host_game_teams() && player->team != NONE)
		{
			size_t len = ustrlen(where);

			usnprintf(where + len, size - 1 - len, L"%s%s team", len ? L"\n" : L"", host_team_name(player->team));
		}
		if (host_menu.choosing == _host_controls_ban)
			usnprintf(status, size - 1, L"For how long? They can't join until then.");
		else if (host_menu.choosing == _host_controls_mute)
			usnprintf(status, size - 1, L"For how long? No chat or voice.");
		else if (host_menu.choosing == _host_button_teleport)
			usnprintf(status, size - 1, L"Bring them beside you, or go to them.");
		else if (!lobby && game_engine_running() && game_engine_has_teams() &&
			!TEST_FLAG(player->actions, _host_controls_move_team))
		{
			usnprintf(status, size - 1, (host_remote() ? host_flag(_network_admin_flag_standard) :
				network_standard_hosting()) ? L"Players move teams only when everyone is on GOAT H1." :
				L"Players can't move teams in a Legacy game.");
		}
		break;
	}
	case _host_tab_game:
		if (chosen != NONE)
		{
			wchar_t label[HOST_CONTROLS_TEXT_LENGTH];

			host_game_row_text(host_menu.game_rows[chosen], label, where, status, size);
			ustrncpy(title, label, size - 1);
			title[size - 1] = 0;
		}
		else
		{
			usnprintf(title, size - 1, L"Game");
			usnprintf(status, size - 1, lobby ? L"Change the next game before it starts." :
				L"Change the game while it plays. Choose a row to see what it does.");
		}
		break;
	case _host_tab_rules:
		if (chosen != NONE)
		{
			wchar_t label[HOST_CONTROLS_TEXT_LENGTH];

			network_host_rules_row(host_menu.rule_rows[chosen], label, where, status, size);
			ustrncpy(title, label, size - 1);
			title[size - 1] = 0;
		}
		else
		{
			usnprintf(title, size - 1, L"Rules");
			usnprintf(status, size - 1, lobby ? L"The lobby's game's rules. B goes back to GAME." :
				L"Change the rules while the game plays. B goes back to GAME.");
		}
		break;
	case _host_tab_maps:
	{
		struct host_game_map const *map = host_chosen_map();
		wchar_t gametype[HOST_CONTROLS_TEXT_LENGTH];

		if (host_cooperative())
		{
			if (!map)
			{
				usnprintf(title, size - 1, L"Levels");
				usnprintf(where, size - 1, L"%s", host_difficulty_name(host_difficulty()));
				usnprintf(status, size - 1, L"Choose the difficulty (left and right), then a level: "
					L"play it now, or after this one.");
				break;
			}
			lobby_board_map_text(map->level, title, size);
			usnprintf(where, size - 1, L"%s%s", host_difficulty_name(host_difficulty()),
				map->custom ? L"\nCustom Edition" : L"");
			if (host_confirming((short)(_host_button_map_now + HOST_CONFIRM_BUTTON)))
				usnprintf(status, size - 1, L"Press PLAY NOW again: this level ends for everyone, "
					L"and this one starts from the lobby.");
			else
				usnprintf(status, size - 1, lobby ? L"Play it in this lobby." :
					L"Play it now, or after this level in place of the next one.");
			break;
		}
		host_gametype_shown(gametype, NUMBEROF(gametype));
		if (!map)
		{
			usnprintf(title, size - 1, L"Maps");
			usnprintf(where, size - 1, L"%s", gametype);
			if (!host_remote() && network_host_game_maps_left_out())
				usnprintf(status, size - 1, L"%ld more maps aren't listed: the list holds %d.",
					network_host_game_maps_left_out(), MAXIMUM_HOST_GAME_MAPS);
			else
				usnprintf(status, size - 1, host_gametype() ? L"Choose the gametype (left and right), "
					L"then a map: play it now, after this game, or add it to the playlist." :
					L"CURRENT keeps this game's gametype, score, time and rules. Choose a map, or another gametype "
					L"(left and right).");
			break;
		}
		lobby_board_map_text(map->level, title, size);
		usnprintf(where, size - 1, L"%s%s", gametype, map->custom ? L"\nCustom Edition" : L"");
		if (host_confirming((short)(_host_button_map_now + HOST_CONFIRM_BUTTON)))
			usnprintf(status, size - 1, L"Press PLAY NOW again: this game ends, with no scores, and this one starts.");
		else
			usnprintf(status, size - 1, lobby ? L"Play it here, or add it to the playlist." :
				L"Play it now, next, or add it to the playlist.");
		break;
	}
	case _host_tab_playlist:
	{
		struct server_rotation const *playlist = host_playlist();

		if (host_cooperative())
		{
			char level[HOST_GAME_MAP_SIZE];
			short difficulty;
			boolean now;

			usnprintf(title, size - 1, L"Next level");
			if (chosen != NONE && network_host_game_cooperative_next(level, sizeof(level), &difficulty, &now))
			{
				network_host_game_cooperative_text(level, difficulty, where, size);
				usnprintf(status, size - 1, now ? L"Starting now." :
					L"Plays after this level, in place of the campaign's next one.");
			}
			else
				usnprintf(status, size - 1, L"The campaign's next level plays after this one. Pick another from MAPS.");
			break;
		}
		if (chosen == NONE)
		{
			usnprintf(title, size - 1, L"Playlist");
			usnprintf(status, size - 1, playlist->count ?
				L"After each game the next one loads. Choose a game to play it, or take it out." :
				L"Add games from MAPS: after each game the next one loads.");
			break;
		}
		if (host_menu.chosen_entry == HOST_PLAYLIST_CHANGE)
		{
			struct server_entry change;
			boolean now;

			network_host_game_next(&change, &now);
			usnprintf(title, size - 1, L"Next game");
			network_host_game_entry_shown(&change, where, size);
			usnprintf(status, size - 1, now ? L"Starting now." : L"Plays after this game. The playlist goes on after it.");
			break;
		}
		if (host_menu.chosen_entry >= 0 && host_menu.chosen_entry < playlist->count)
		{
			struct server_entry const *entry = &playlist->entries[host_menu.chosen_entry];
			wchar_t reason[HOST_CONTROLS_TEXT_LENGTH];

			usnprintf(title, size - 1, L"Game %d", host_menu.chosen_entry + 1);
			network_host_game_entry_shown(entry, where, size);
			text_to_wide(entry->rejected, reason, NUMBEROF(reason));
			if (host_confirming((short)(_host_button_playlist_clear + HOST_CONFIRM_BUTTON)))
				usnprintf(status, size - 1, L"Press again to take every game out.");
			else if (reason[0])
				usnprintf(status, size - 1, L"%s", reason);
			else
				usnprintf(status, size - 1, lobby ? L"Play it in this lobby, or take it out." :
					L"Play it now or next, or take it out.");
		}
		break;
	}
	case _host_tab_bots:
	{
		struct host_controls_player const *bot = host_chosen_bot();

		if (chosen != NONE && host_menu.chosen_bot_row != NONE)
		{
			wchar_t label[HOST_CONTROLS_TEXT_LENGTH];

			network_host_controls_bot_row(host_menu.chosen_bot_row, label, where, status, size);
			ustrncpy(title, label, size - 1);
			title[size - 1] = 0;
			if (host_menu.chosen_bot_row == _host_bot_row_balance &&
				host_confirming((short)(host_menu.chosen_bot_row + HOST_CONFIRM_BOT_ROW)))
			{
				usnprintf(status, size - 1, L"Press again: those who move die and respawn.");
			}
		}
		else if (bot)
		{
			ustrncpy(title, bot->name, size - 1);
			title[size - 1] = 0;
			usnprintf(where, size - 1, L"A bot%s%s%s", host_game_teams() && bot->team != NONE ? L"\n" : L"",
				host_game_teams() && bot->team != NONE ? host_team_name(bot->team) : L"",
				host_game_teams() && bot->team != NONE ? L" team" : L"");
			usnprintf(status, size - 1, TEST_FLAG(bot->actions, _host_controls_kick) ?
				L"Take it out of the game: one bot fewer plays." : L"The matchmaking playlist keeps its bots.");
		}
		else
		{
			usnprintf(title, size - 1, L"Bots");
			usnprintf(status, size - 1, !network_host_controls_bots_play() ?
				L"Bots do not play Race: these apply from the next game." : lobby ?
				L"Change the bots before the game starts. Choose a bot to take it out." :
				L"Change the bots while the game plays. Choose a bot to take it out.");
		}
		break;
	}
	default:
		if (chosen != NONE)
		{
			struct host_controls_ban const *ban = &host_menu.bans[chosen];
			wchar_t reason[HOST_CONTROLS_TEXT_LENGTH];

			text_to_wide(ban->players[0] ? ban->players : ban->address, title, size);
			text_to_wide(ban->reason, reason, NUMBEROF(reason));
			if (ban->when[0])
			{
				wchar_t when[HOST_CONTROLS_BAN_WHEN_SIZE];

				text_to_wide(ban->when, when, HOST_CONTROLS_BAN_WHEN_SIZE);
				usnprintf(where, size - 1, L"Banned %s", when);
			}
			usnprintf(status, size - 1, L"%s", reason[0] ? reason : L"Banned by hand in bans.txt");
		}
		else
		{
			usnprintf(title, size - 1, L"Bans");
			usnprintf(status, size - 1, L"Players you ban are listed here. They can't join your games until you unban them.");
		}
		break;
	}
	if (notice)
		ustrncpy(status, host_menu.notice, size - 1);
	title[size - 1] = where[size - 1] = status[size - 1] = 0;
}

int pc_menu_host_ctrl_value(char const *name, char *value, unsigned long size)
{
	if (!value || !size)
		return 0;
	value[0] = 0;
	if (!strcmp(name, "host_ctrl.title"))
	{
		snprintf(value, size, "%s", host_remote() ? "SERVER CONTROLS" : "HOST CONTROLS");
		return 1;
	}
	if (!strcmp(name, "host_ctrl.detail"))
	{
		switch (host_menu.tab)
		{
		case _host_tab_players:
			snprintf(value, size, "%d %s", (int)host_menu.player_count,
				host_menu.player_count == 1 ? "PLAYER" : "PLAYERS");
			break;
		case _host_tab_rules:
			snprintf(value, size, "GAME \xC2\xB7 RULES");
			break;
		case _host_tab_maps:
			snprintf(value, size, "%d %s", (int)host_menu.map_count, host_cooperative() ?
				(host_menu.map_count == 1 ? "LEVEL" : "LEVELS") : (host_menu.map_count == 1 ? "MAP" : "MAPS"));
			break;
		case _host_tab_playlist:
			snprintf(value, size, "%d %s", (int)host_entry_count(), host_entry_count() == 1 ? "GAME" : "GAMES");
			break;
		case _host_tab_bans:
			snprintf(value, size, "%d %s", (int)host_menu.ban_count, host_menu.ban_count == 1 ? "BAN" : "BANS");
			break;
		case _host_tab_bots:
			snprintf(value, size, "%d %s", (int)host_menu.bot_count, host_menu.bot_count == 1 ? "BOT" : "BOTS");
			break;
		default:
			snprintf(value, size, "%s", host_lobby() ? "LOBBY" : "IN GAME");
			break;
		}
		return 1;
	}
	if (!strcmp(name, "host_ctrl.tab"))
	{
		snprintf(value, size, "%s", host_ctrl_tab_id(host_menu.tab));
		return 1;
	}
	if (!strcmp(name, "host_ctrl.has_bots"))
		return network_host_controls_bots_tab() ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_ctrl.empty"))
	{
		switch (host_menu.tab)
		{
		case _host_tab_players: snprintf(value, size, "No players in the game."); break;
		case _host_tab_bans: snprintf(value, size, "No banned players."); break;
		case _host_tab_playlist: snprintf(value, size, "Playlist is empty. Add games from MAPS."); break;
		case _host_tab_maps: snprintf(value, size, "No maps available."); break;
		default: snprintf(value, size, "Nothing to show."); break;
		}
		return 1;
	}
	if (!strcmp(name, "host_ctrl.panel.title") || !strcmp(name, "host_ctrl.panel.where") ||
		!strcmp(name, "host_ctrl.panel.status"))
	{
		wchar_t title[HOST_CONTROLS_TEXT_LENGTH];
		wchar_t where[HOST_CONTROLS_TEXT_LENGTH];
		wchar_t status[HOST_CONTROLS_TEXT_LENGTH];

		host_ctrl_panel_texts(title, where, status, HOST_CONTROLS_TEXT_LENGTH);
		if (!strcmp(name, "host_ctrl.panel.title"))
			host_map_wide_to_utf8(title, value, size, FALSE);
		else if (!strcmp(name, "host_ctrl.panel.where"))
			host_map_wide_to_utf8(where, value, size, TRUE);
		else
			host_map_wide_to_utf8(status, value, size, TRUE);
		return value[0] != 0;
	}
	if (!strncmp(name, "host_ctrl.act", 13) && name[13] >= '0' && name[13] <= '3')
	{
		short slot = (short)(name[13] - '0');
		short action = host_ctrl_slot_action(slot);

		if (action == NONE)
			return 0;
		if (!name[14])
		{
			snprintf(value, size, "1");
			return 1;
		}
		if (!strcmp(name + 14, ".label"))
		{
			short chosen = host_chosen_entry();
			struct host_controls_player const *player =
				host_menu.tab == _host_tab_players && chosen != NONE ? &host_menu.players[chosen] : NULL;
			wchar_t text[HOST_CONTROLS_TEXT_LENGTH];

			host_button_text(action, player, text, NUMBEROF(text));
			host_map_wide_to_utf8(text, value, size, FALSE);
			return value[0] != 0;
		}
	}
	return 0;
}

static short host_ctrl_action_index(short row)
{
	if (row == NONE)
		return host_ctrl.chosen;
	if (!ui_widget_port_hover_focused() && !ui_widget_port_touch_menus() &&
		(host_ctrl.chosen < host_ctrl.first || host_ctrl.chosen >= host_ctrl.first + host_ctrl.shown))
	{
		return host_ctrl.chosen;
	}
	return (short)(host_ctrl.first + row);
}

static boolean host_ctrl_run_button(struct widget_instance *widget, short slot)
{
	short action = host_ctrl_slot_action(slot);
	struct host_controls_player *player = host_chosen_player();
	struct host_game_map const *map = host_chosen_map();
	wchar_t name[16];
	char text[SERVER_ENTRY_TEXT_SIZE];
	char reason[SERVER_REASON_SIZE];

	if (text_field_editing(widget))
	{
		text_field_end(TRUE);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (action == NONE)
		return FALSE;
	name[0] = 0;
	if (player)
	{
		ustrncpy(name, player->name, NUMBEROF(name) - 1);
		name[NUMBEROF(name) - 1] = 0;
	}
	switch (action)
	{
	case _host_controls_kick:
		if (!player || !host_kick(player, FALSE, 0, NULL))
			break;
		host_notice(L"%s was kicked.", name);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_controls_ban:
	case _host_controls_mute:
		if (!player)
			break;
		host_menu.choosing = action;
		host_menu.reason[0] = 0;
		host_ctrl_buttons_refresh();
		menu_screen_tall_focus_panel(widget);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	case _host_button_ban_hour:
	case _host_button_ban_day:
	case _host_button_ban_forever:
		if (!player || !host_kick(player, TRUE, action == _host_button_ban_hour ? HOST_BAN_HOUR :
			action == _host_button_ban_day ? HOST_BAN_DAY : 0, host_menu.reason))
		{
			break;
		}
		host_menu.choosing = NONE;
		host_notice(action == _host_button_ban_hour ? L"%s is banned for an hour." :
			action == _host_button_ban_day ? L"%s is banned for a day." : L"%s is banned.", name);
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = host_ctrl.chosen;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_ban_reason:
		if (host_ctrl_keyboard_launch(HOST_CTRL_KB_REASON, host_menu.reason, HOST_CONTROLS_REASON_LENGTH,
			L"BAN REASON", L"Optional reason recorded with the ban", FALSE))
		{
			return TRUE;
		}
		text_field_begin(widget, host_menu.reason, HOST_CONTROLS_REASON_LENGTH, host_reason_done);
		text_field.enter_ends = TRUE;
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	case _host_button_mute_short:
	case _host_button_mute_hour:
	case _host_button_mute_day:
		if (!player || !host_mute(player, action == _host_button_mute_short ? HOST_MUTE_SHORT :
			action == _host_button_mute_hour ? HOST_MUTE_HOUR : HOST_MUTE_DAY))
		{
			break;
		}
		host_menu.choosing = NONE;
		host_notice(action == _host_button_mute_short ? L"%s is muted for 10 minutes." :
			action == _host_button_mute_hour ? L"%s is muted for an hour." : L"%s is muted for a day.", name);
		host_ctrl_buttons_refresh();
		menu_screen_tall_focus_panel(widget);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_unmute:
		if (!player || !host_mute(player, 0))
			break;
		host_notice(L"%s can talk again.", name);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_cancel:
		host_menu.choosing = NONE;
		host_ctrl_buttons_refresh();
		menu_screen_tall_focus_panel(widget);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	case _host_button_teleport:
		if (!player)
			break;
		host_menu.choosing = action;
		host_ctrl_buttons_refresh();
		menu_screen_tall_focus_panel(widget);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	case _host_controls_bring:
	case _host_controls_go_to:
		if (!player || !host_teleport(player, action == _host_controls_go_to))
			break;
		host_menu.choosing = NONE;
		host_notice(action == _host_controls_bring ? L"%s was brought to you." : L"You went to %s.", name);
		host_ctrl_buttons_refresh();
		menu_screen_tall_focus_panel(widget);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_controls_move_team:
		if (!player || !host_move(player))
			break;
		host_notice(player->team == 1 ? L"%s moves to Red." : L"%s moves to Blue.", name);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_map_now:
	case _host_button_map_after:
		if (host_cooperative())
		{
			if (!map)
				break;
			if (action == _host_button_map_now && !host_lobby() &&
				!host_confirmed((short)(action + HOST_CONFIRM_BUTTON)))
			{
				return TRUE;
			}
			if (!host_play_level(map->level, action == _host_button_map_now ? _host_game_now : _host_game_after))
				break;
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return TRUE;
		}
		if (!host_map_entry_text(map, FALSE, text, sizeof(text)))
			break;
		if (action == _host_button_map_now && !host_lobby() &&
			!host_confirmed((short)(action + HOST_CONFIRM_BUTTON)))
		{
			return TRUE;
		}
		if (!host_play(text, action == _host_button_map_now ? _host_game_now : _host_game_after, NONE))
			break;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_map_add:
		if (!map)
			break;
		if (!host_map_entry_text(map, TRUE, text, sizeof(text)))
		{
			host_notice(L"Choose a gametype (left and right) to add this map to the playlist.", NULL);
			break;
		}
		if (host_remote())
		{
			if (!host_ask(_network_admin_rotation_add, NULL, 0, text))
				break;
			host_notice(L"Added to the server's rotation.", NULL);
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return TRUE;
		}
		if (!network_host_game_playlist_add(text, reason, sizeof(reason)))
		{
			host_notice_text(reason);
			break;
		}
		{
			wchar_t count[16];

			usnprintf(count, NUMBEROF(count) - 1, L"%d", host_playlist()->count);
			count[NUMBEROF(count) - 1] = 0;
			host_notice(L"Added: the playlist has %s games.", count);
		}
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_entry_now:
	case _host_button_entry_next:
	{
		struct server_rotation const *playlist = host_playlist();

		if (host_menu.chosen_entry < 0 || host_menu.chosen_entry >= playlist->count)
			break;
		if (action == _host_button_entry_now && !host_lobby() &&
			!host_confirmed((short)(action + HOST_CONFIRM_BUTTON)))
		{
			return TRUE;
		}
		snprintf(text, sizeof(text), "%s", playlist->entries[host_menu.chosen_entry].text);
		if (!host_play(text, action == _host_button_entry_now ? _host_game_now : _host_game_after,
			host_menu.chosen_entry))
		{
			break;
		}
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	case _host_button_entry_remove:
		if (host_remote() ? !host_ask(_network_admin_rotation_remove, NULL, host_menu.chosen_entry, NULL) :
			!network_host_game_playlist_remove(host_menu.chosen_entry))
		{
			break;
		}
		host_notice(L"Taken out of the playlist.", NULL);
		host_menu.chosen_entry = NONE;
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = host_ctrl.chosen;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_playlist_clear:
		if (!host_confirmed((short)(action + HOST_CONFIRM_BUTTON)))
			return TRUE;
		if (!network_host_game_playlist_set("", reason, sizeof(reason)))
			break;
		host_notice(L"The playlist is empty.", NULL);
		host_menu.chosen_entry = NONE;
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = 0;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_change_cancel:
		network_host_game_cancel();
		host_notice(L"The change is cancelled.", NULL);
		host_menu.chosen_entry = NONE;
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = 0;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	case _host_button_bot_remove:
	{
		struct host_controls_player *bot = host_chosen_bot();

		if (!bot)
			break;
		ustrncpy(name, bot->name, NUMBEROF(name) - 1);
		name[NUMBEROF(name) - 1] = 0;
		if (!host_kick(bot, FALSE, 0, NULL))
			break;
		host_notice(L"%s left the game.", name);
		host_menu.chosen_bot_valid = FALSE;
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = host_ctrl.chosen;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	case _host_button_unban:
		if (!host_menu.chosen_ban[0])
			break;
		if (host_remote())
		{
			short idx;

			if (!host_ask(_network_admin_unban, NULL, atol(host_menu.chosen_ban), NULL))
				break;
			for (idx = 0; idx < host_menu.ban_count; idx++)
			{
				if (!strcmp(host_menu.ban_lines[idx], host_menu.chosen_ban))
				{
					wchar_t names[HOST_CONTROLS_TEXT_LENGTH];

					text_to_wide(host_menu.bans[idx].players[0] ? host_menu.bans[idx].players :
						host_menu.bans[idx].address, names, HOST_CONTROLS_TEXT_LENGTH);
					host_notice(L"%s can join again.", names);
				}
			}
			host_menu.chosen_ban[0] = 0;
			host_ctrl.refocus = TRUE;
			host_ctrl.refocus_target = host_ctrl.chosen;
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return TRUE;
		}
		if (!network_host_controls_unban(host_menu.chosen_ban))
			break;
		{
			struct host_controls_ban ban;
			wchar_t names[HOST_CONTROLS_TEXT_LENGTH];

			network_host_controls_ban_parse(host_menu.chosen_ban, &ban);
			text_to_wide(ban.players[0] ? ban.players : ban.address, names, HOST_CONTROLS_TEXT_LENGTH);
			host_notice(L"%s can join again.", names);
		}
		host_menu.chosen_ban[0] = 0;
		host_menu.bans_read = FALSE;
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_target = host_ctrl.chosen;
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	default:
		break;
	}
	ui_play_audio_feedback_sound(SOUND_ERROR);
	return TRUE;
}

int pc_menu_host_ctrl_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted)
{
	boolean widget_deleted = FALSE;

	*deleted = FALSE;
	if (!strncmp(name, "host_ctrl tab ", 14))
	{
		char const *id = name + 14;
		short tab = NONE;

		if (!strcmp(id, "players")) tab = _host_tab_players;
		else if (!strcmp(id, "game")) tab = _host_tab_game;
		else if (!strcmp(id, "maps")) tab = _host_tab_maps;
		else if (!strcmp(id, "playlist")) tab = _host_tab_playlist;
		else if (!strcmp(id, "bans")) tab = _host_tab_bans;
		else if (!strcmp(id, "bots")) tab = _host_tab_bots;
		if (tab == NONE)
			return FALSE;
		if (tab == _host_tab_bots && !network_host_controls_bots_tab())
			return FALSE;
		host_tab_set(tab);
		host_ctrl.editing_tab = NONE;
		host_ctrl.editing_id = NONE;
		host_ctrl.refocus = TRUE;
		host_ctrl.refocus_center = FALSE;
		host_ctrl.refocus_target = 0;
		host_menu.focus_first = FALSE;
		return TRUE;
	}
	if (!strcmp(name, "host_ctrl back"))
	{
		if (text_field_editing(NULL))
		{
			text_field_end(FALSE);
			host_ctrl.editing_tab = NONE;
			host_ctrl.editing_id = NONE;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		if (host_menu.choosing != NONE)
		{
			host_menu.choosing = NONE;
			host_ctrl_buttons_refresh();
			menu_screen_tall_focus_panel(widget);
			ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}
		if (menu_screen_tall_panel_focused(widget))
		{
			host_ctrl.refocus = TRUE;
			host_ctrl.refocus_center = FALSE;
			host_ctrl.refocus_target = host_ctrl.chosen;
			ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}
		if (host_menu.tab == _host_tab_rules)
		{
			host_tab_set(_host_tab_game);
			host_ctrl.refocus = TRUE;
			host_ctrl.refocus_center = FALSE;
			host_ctrl.refocus_target = 0;
			host_menu.focus_first = FALSE;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		menu_tags_back(widget, event, &widget_deleted);
		*deleted = widget_deleted;
		return TRUE;
	}
	if (!strncmp(name, "host_ctrl act ", 14) && name[14] >= '0' && name[14] <= '3')
	{
		return host_ctrl_run_button(widget, (short)(name[14] - '0'));
	}
	if (!strcmp(name, "host_ctrl row"))
	{
		short entry = host_ctrl_action_index(row);

		if (entry < 0 || entry >= host_entry_count())
			return FALSE;
		host_ctrl.chosen = entry;
		host_choose(entry);
		if (host_menu.tab == _host_tab_game)
		{
			short game_row = host_menu.game_rows[entry];

			if (game_row == _host_game_checkpoints)
			{
				if (!pc_menu_checkpoints_open_in_game(widget, &widget_deleted))
					ui_play_audio_feedback_sound(SOUND_ERROR);
				*deleted = widget_deleted;
				return TRUE;
			}
			if (game_row == _host_game_announce || game_row == _host_game_password)
			{
				if (text_field_editing(NULL))
				{
					text_field_end(TRUE);
					host_ctrl.editing_tab = NONE;
					host_ctrl.editing_id = NONE;
					ui_play_audio_feedback_sound(SOUND_FORWARD);
					return TRUE;
				}
				if (host_ctrl_keyboard_launch(game_row == _host_game_announce ? HOST_CTRL_KB_ANNOUNCE : HOST_CTRL_KB_PASSWORD,
					game_row == _host_game_announce ? "" : multiplayer.game_password,
					game_row == _host_game_announce ? HOST_CONTROLS_ANNOUNCE_LENGTH : PASSWORD_LENGTH,
					game_row == _host_game_announce ? L"ANNOUNCE" : L"PASSWORD",
					game_row == _host_game_announce ? L"Message shown to every player" : L"Password required to join",
					game_row == _host_game_password))
				{
					return TRUE;
				}
				host_game_row_change(widget, game_row, 0);
				if (text_field_editing(NULL))
				{
					text_field.enter_ends = TRUE;
					host_ctrl.editing_tab = _host_tab_game;
					host_ctrl.editing_id = game_row;
				}
				return TRUE;
			}
			host_game_row_change(widget, game_row, 0);
			if (host_menu.focus_first)
			{
				host_ctrl.refocus = TRUE;
				host_ctrl.refocus_center = FALSE;
				host_ctrl.refocus_target = 0;
				host_menu.focus_first = FALSE;
			}
			return TRUE;
		}
		if (host_menu.tab == _host_tab_bots && entry < host_menu.bot_row_count)
		{
			host_bot_row_change(host_menu.bot_rows[entry], 0);
			return TRUE;
		}
		if (host_menu.tab == _host_tab_rules)
		{
			short rule = host_menu.rule_rows[entry];

			if (rule == _host_rule_save)
			{
				if (text_field_editing(NULL))
				{
					text_field_end(TRUE);
					host_ctrl.editing_tab = NONE;
					host_ctrl.editing_id = NONE;
					ui_play_audio_feedback_sound(SOUND_FORWARD);
					return TRUE;
				}
				if (host_ctrl_keyboard_launch(HOST_CTRL_KB_SAVE_RULE, "", HOST_RULES_NAME_LENGTH,
					L"SAVE AS GAMETYPE", L"Name for the saved custom gametype", FALSE))
				{
					return TRUE;
				}
				host_rule_change(widget, rule, 0);
				if (text_field_editing(NULL))
				{
					text_field.enter_ends = TRUE;
					host_ctrl.editing_tab = _host_tab_rules;
					host_ctrl.editing_id = rule;
				}
				return TRUE;
			}
			host_rule_change(widget, rule, 0);
			return TRUE;
		}
		if (host_menu.tab == _host_tab_maps && entry == 0)
		{
			host_maps_first_step(1);
			ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}
		host_ctrl_buttons_refresh();
		if (host_ctrl.button_count > 0 && menu_screen_tall_focus_panel(widget))
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		else
			ui_play_audio_feedback_sound(SOUND_ERROR);
		return TRUE;
	}
	if (!strcmp(name, "host_ctrl left") || !strcmp(name, "host_ctrl right"))
	{
		short step = !strcmp(name, "host_ctrl left") ? -1 : 1;
		short entry = host_ctrl_action_index(row);

		if (entry < 0 || entry >= host_entry_count() || text_field_editing(NULL))
			return FALSE;
		if (host_menu.tab == _host_tab_maps && entry == 0)
		{
			host_maps_first_step(step);
			ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}
		if (host_menu.tab == _host_tab_rules)
		{
			if (host_menu.rule_rows[entry] == _host_rule_save)
				return FALSE;
			host_choose(entry);
			host_rule_change(widget, host_menu.rule_rows[entry], step);
			return TRUE;
		}
		if (host_menu.tab == _host_tab_bots)
		{
			if (entry >= host_menu.bot_row_count || host_menu.bot_rows[entry] == _host_bot_row_balance)
				return FALSE;
			host_choose(entry);
			host_bot_row_change(host_menu.bot_rows[entry], step);
			return TRUE;
		}
		if (host_menu.tab != _host_tab_game)
			return FALSE;
		host_choose(entry);
		if (!host_ctrl_game_row_is_spinner(host_menu.game_rows[entry]))
			return FALSE;
		host_game_row_change(widget, host_menu.game_rows[entry], step);
		return TRUE;
	}
	return FALSE;
}
