/* ---------- Host map select (screens/host_map_select.xml,
docs/menu_screens.md): in place of connected_map_select_wrapper under the new
menu engine. Included by menu_functions.c after goat_settings.inc.

Uses menu_scroll.c (<table style="plate" scroll="pixel">) for smooth mousewheel
and scrollbar navigation, folder tabs by map category (Multiplayer, Custom,
MCC, Campaign, Custom Co-op, MCC Co-op), cross-category band search, and a
live preview panel with map/mission artwork, player counts, and descriptions. */

void network_game_server_pause_countdown(void *server, boolean pause_countdown);
boolean menu_tags_open(struct widget_instance *widget, struct event_record *event, char const *screen,
	boolean *deleted);
void menu_tags_back(struct widget_instance *widget, struct event_record *event, boolean *deleted);

#define HOST_MAP_GAMETYPE_SCREEN "main_menu/multiplayer_type_select/connected/gametype_select_screen_wrapper"
#define HOST_MAP_SERVER_SETUP_SCREEN "main_menu/multiplayer_type_select/server_settings/server_settings_screen"
#define HOST_MAP_SEARCH_LENGTH 32
#define HOST_MAP_SEARCH_ROWS 512

struct host_map_search_row
{
	short kind;
	/* NONE for a category heading; else the category's entry (for MCC, the
	catalog index directly so search reaches maps inside folders) */
	short entry;
};

static struct
{
	boolean opened_once;
	boolean hosting;
	/* opened from host_server_setup's MAP row (or Lobby's MAP choice): selecting
	a map returns straight back instead of advancing through the legacy wizard */
	boolean picker;
	boolean picker_from_lobby;
	short kind;
	short step;
	short map_count;
	/* the campaign/co-op map whose difficulties are listed */
	short level_kind;
	short level;
	short level_row;
	/* table state */
	short first;
	short chosen;
	short shown;
	boolean refocus;
	boolean refocus_center;
	short refocus_target;
	unsigned mcc_generation;
	/* cross-category search */
	char search[HOST_MAP_SEARCH_LENGTH];
	char search_built[HOST_MAP_SEARCH_LENGTH];
	short search_count;
	short search_matches;
	struct host_map_search_row search_rows[HOST_MAP_SEARCH_ROWS];
} host_map;

static struct menu_scroll host_map_scroll;

static boolean host_lobby_open_map_picker(struct widget_instance *widget, struct event_record *event, boolean *deleted)
{
	host_map.picker = TRUE;
	host_map.picker_from_lobby = TRUE;
	ui_play_audio_feedback_sound(SOUND_FORWARD);
	return menu_tags_open(widget, event, "main_menu/multiplayer_type_select/connected/connected_map_select_wrapper", deleted);
}
static short host_map_scroll_told = NONE;
static float host_map_scroll_pointer_was = -1.0f;

static char const *host_map_tab_id(short kind)
{
	switch (kind)
	{
	case MAP_KIND_MULTIPLAYER: return "multiplayer";
	case MAP_KIND_CUSTOM_MULTIPLAYER: return "custom_mp";
	case MAP_KIND_MCC_MULTIPLAYER: return "mcc_mp";
	case MAP_KIND_SINGLEPLAYER: return "campaign";
	case MAP_KIND_CUSTOM_SINGLEPLAYER: return "custom_sp";
	case MAP_KIND_MCC_SINGLEPLAYER: return "mcc_sp";
	default: return "multiplayer";
	}
}

static char const *host_map_kind_heading(short kind)
{
	switch (kind)
	{
	case MAP_KIND_MULTIPLAYER: return "MULTIPLAYER";
	case MAP_KIND_CUSTOM_MULTIPLAYER: return "CUSTOM";
	case MAP_KIND_MCC_MULTIPLAYER: return "MCC";
	case MAP_KIND_SINGLEPLAYER: return "CAMPAIGN";
	case MAP_KIND_CUSTOM_SINGLEPLAYER: return "CUSTOM CO-OP";
	case MAP_KIND_MCC_SINGLEPLAYER: return "MCC CO-OP";
	default: return "MAPS";
	}
}

static boolean host_map_tab_available(short kind)
{
	switch (kind)
	{
	case MAP_KIND_MULTIPLAYER:
		return TRUE;
	case MAP_KIND_CUSTOM_MULTIPLAYER:
		return custom_edition_maps_count(FALSE) > 0;
	case MAP_KIND_MCC_MULTIPLAYER:
		return mcc_maps_type_count(FALSE) > 0;
	case MAP_KIND_SINGLEPLAYER:
		return host_map.hosting;
	case MAP_KIND_CUSTOM_SINGLEPLAYER:
		return host_map.hosting && custom_edition_maps_count(TRUE) > 0;
	case MAP_KIND_MCC_SINGLEPLAYER:
		return host_map.hosting && mcc_maps_type_count(TRUE) > 0;
	default:
		return FALSE;
	}
}

static boolean host_map_searching(void)
{
	return host_map.step == MAP_STEP_MAPS && host_map.search[0] != 0;
}

static char host_map_ascii_lower(char c)
{
	return c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
}

static boolean host_map_contains_ci(char const *haystack, char const *needle, long needle_length)
{
	long i;

	if (!haystack || !needle || needle_length <= 0)
		return FALSE;
	for (; *haystack; haystack++)
	{
		for (i = 0; i < needle_length && haystack[i]; i++)
		{
			if (host_map_ascii_lower(haystack[i]) != host_map_ascii_lower(needle[i]))
				break;
		}
		if (i == needle_length)
			return TRUE;
	}
	return FALSE;
}

/* TRUE if every whitespace-separated word in query appears in name or desc */
static boolean host_map_matches_query(char const *query, char const *name, char const *desc)
{
	char const *at = query;

	while (*at)
	{
		char const *start;
		long length;

		while (*at == ' ' || *at == '\t')
			at++;
		if (!*at)
			break;
		start = at;
		while (*at && *at != ' ' && *at != '\t')
			at++;
		length = (long)(at - start);
		if (!host_map_contains_ci(name, start, length) && !host_map_contains_ci(desc, start, length))
			return FALSE;
	}
	return TRUE;
}

/* Convert a wide string to UTF-8 preserving newlines (stripping \r and
collapsing runs of more than two newlines so descriptions wrap cleanly). */
static void host_map_wide_to_utf8(wchar_t const *text, char *out, unsigned long size, boolean keep_lines)
{
	unsigned long out_index = 0;
	int newlines = 0;

	if (!size)
		return;
	if (!text)
	{
		out[0] = 0;
		return;
	}
	for (; *text && out_index + 4 < size; text++)
	{
		unsigned int ch = (unsigned int)(unsigned short)*text;

		if (ch == '\r')
			continue;
		if (ch == '\n')
		{
			if (!keep_lines)
			{
				if (out_index && out[out_index - 1] != ' ')
					out[out_index++] = ' ';
				continue;
			}
			if (!out_index || newlines >= 2)
				continue;
			out[out_index++] = '\n';
			newlines++;
			continue;
		}
		newlines = 0;
		if (ch < 0x80)
			out[out_index++] = (char)ch;
		else if (ch < 0x800)
		{
			out[out_index++] = (char)(0xC0 | (ch >> 6));
			out[out_index++] = (char)(0x80 | (ch & 0x3F));
		}
		else
		{
			out[out_index++] = (char)(0xE0 | (ch >> 12));
			out[out_index++] = (char)(0x80 | ((ch >> 6) & 0x3F));
			out[out_index++] = (char)(0x80 | (ch & 0x3F));
		}
	}
	while (out_index && (out[out_index - 1] == ' ' || out[out_index - 1] == '\n'))
		out_index--;
	out[out_index] = 0;
}

static wchar_t const *host_map_ustr(char const *tag_name, short index)
{
	long tag_index = tag_loaded('ustr', tag_name);

	return tag_index != NONE ? unicode_string_list_get_string(tag_index, index) : NULL;
}

/* Extract a player-count line (e.g. "2-8 players" -> "2-8 PLAYERS") from a
map description for the table's right-hand info column; FALSE if none. */
static boolean host_map_extract_players(wchar_t const *desc, char *out, unsigned long size)
{
	char utf8[256];
	char const *line;

	if (!desc || !size)
		return FALSE;
	host_map_wide_to_utf8(desc, utf8, sizeof(utf8), TRUE);
	line = utf8;
	while (*line)
	{
		char const *end = line;
		long length;

		while (*end && *end != '\n')
			end++;
		length = (long)(end - line);
		if (length > 0 && length < 32)
		{
			char copy[32];
			long i;

			for (i = 0; i < length; i++)
				copy[i] = line[i];
			copy[length] = 0;
			if (copy[0] >= '0' && copy[0] <= '9' && host_map_contains_ci(copy, "player", 6))
			{
				for (i = 0; copy[i] && (unsigned long)i + 1 < size; i++)
					out[i] = copy[i] >= 'a' && copy[i] <= 'z' ? (char)(copy[i] - ('a' - 'A')) : copy[i];
				out[i] = 0;
				return TRUE;
			}
		}
		line = *end ? end + 1 : end;
	}
	return FALSE;
}

static void host_map_item_name(short kind, short entry, boolean from_search, wchar_t *out, short size)
{
	wchar_t temp[ROW_TEXT_LENGTH];
	wchar_t const *source = NULL;

	if (size <= 0)
		return;
	out[0] = 0;
	switch (kind)
	{
	case MAP_KIND_MULTIPLAYER:
		multiplayer_map_text(entry, temp);
		source = temp;
		break;
	case MAP_KIND_SINGLEPLAYER:
		map_level_text(entry, temp);
		source = temp;
		break;
	case MAP_KIND_CUSTOM_MULTIPLAYER:
		source = custom_edition_maps_name(custom_edition_maps_display_index_of(FALSE, entry));
		break;
	case MAP_KIND_CUSTOM_SINGLEPLAYER:
		source = custom_edition_maps_name(custom_edition_maps_display_index_of(TRUE, entry));
		break;
	case MAP_KIND_MCC_MULTIPLAYER:
	case MAP_KIND_MCC_SINGLEPLAYER:
		if (from_search)
			source = mcc_maps_name(entry);
		else
		{
			struct mcc_map_browser const *browser = &mcc_host_browsers[kind == MAP_KIND_MCC_SINGLEPLAYER];

			mcc_map_browser_title(browser, entry, temp);
			source = temp;
		}
		break;
	default:
		break;
	}
	if (source)
	{
		ustrncpy(out, source, size - 1);
		out[size - 1] = 0;
	}
}

static wchar_t const *host_map_item_description(short kind, short entry, boolean from_search)
{
	switch (kind)
	{
	case MAP_KIND_MULTIPLAYER:
		return host_map_ustr("pc\\main_menu\\multiplayer_type_select\\mp_map_select\\map_data", entry);
	case MAP_KIND_SINGLEPLAYER:
		return host_map_ustr("pc\\main_menu\\solo_level_select\\map_data", entry);
	case MAP_KIND_CUSTOM_MULTIPLAYER:
	case MAP_KIND_CUSTOM_SINGLEPLAYER:
	{
		short display = map_kind_display_index(kind, entry);
		wchar_t const *desc = custom_edition_maps_description(display);

		return desc ? desc :
			host_map_ustr("pc\\main_menu\\multiplayer_type_select\\mp_map_select\\map_data", display);
	}
	case MAP_KIND_MCC_MULTIPLAYER:
	case MAP_KIND_MCC_SINGLEPLAYER:
	{
		short mcc_index = from_search ? entry :
			mcc_map_browser_index(&mcc_host_browsers[kind == MAP_KIND_MCC_SINGLEPLAYER], entry);

		return mcc_index != NONE ? mcc_maps_description(mcc_index) : NULL;
	}
	default:
		return NULL;
	}
}

/* Rebuild the cross-category search list when the search string changes. */
static void host_map_search_rebuild(void)
{
	static short const order[] =
	{
		MAP_KIND_MULTIPLAYER,
		MAP_KIND_CUSTOM_MULTIPLAYER,
		MAP_KIND_MCC_MULTIPLAYER,
		MAP_KIND_SINGLEPLAYER,
		MAP_KIND_CUSTOM_SINGLEPLAYER,
		MAP_KIND_MCC_SINGLEPLAYER,
	};
	short cat_index;

	snprintf(host_map.search_built, sizeof(host_map.search_built), "%s", host_map.search);
	host_map.search_count = 0;
	host_map.search_matches = 0;
	if (!host_map.search[0])
		return;
	for (cat_index = 0; cat_index < (short)NUMBEROF(order); cat_index++)
	{
		short kind = order[cat_index];
		short count, i;
		boolean headed = FALSE;

		if (!host_map_tab_available(kind))
			continue;
		count = map_kind_count(kind, host_map.map_count);
		for (i = 0; i < count && host_map.search_count < HOST_MAP_SEARCH_ROWS - 1; i++)
		{
			short entry = map_kind_mcc(kind) ?
				mcc_maps_type_index(i, kind == MAP_KIND_MCC_SINGLEPLAYER) : i;
			wchar_t wide_name[ROW_TEXT_LENGTH];
			wchar_t const *wide_desc;
			char name_utf8[128], desc_utf8[256];

			if (entry == NONE)
				continue;
			host_map_item_name(kind, entry, TRUE, wide_name, ROW_TEXT_LENGTH);
			wide_desc = host_map_item_description(kind, entry, TRUE);
			host_map_wide_to_utf8(wide_name, name_utf8, sizeof(name_utf8), FALSE);
			host_map_wide_to_utf8(wide_desc, desc_utf8, sizeof(desc_utf8), FALSE);
			if (!host_map_matches_query(host_map.search, name_utf8, desc_utf8))
				continue;
			if (!headed)
			{
				if (host_map.search_count + 2 > HOST_MAP_SEARCH_ROWS)
					break;
				host_map.search_rows[host_map.search_count].kind = kind;
				host_map.search_rows[host_map.search_count].entry = NONE;
				host_map.search_count++;
				headed = TRUE;
			}
			host_map.search_rows[host_map.search_count].kind = kind;
			host_map.search_rows[host_map.search_count].entry = entry;
			host_map.search_count++;
			host_map.search_matches++;
		}
	}
}

static short host_map_row_count(void)
{
	if (host_map.step == MAP_STEP_DIFFICULTIES)
		return NUMBER_OF_GAME_DIFFICULTY_LEVELS;
	if (host_map_searching())
		return host_map.search_count;
	if (map_kind_mcc(host_map.kind))
		return mcc_host_browsers[host_map.kind == MAP_KIND_MCC_SINGLEPLAYER].count;
	return map_kind_count(host_map.kind, host_map.map_count);
}

static boolean host_map_is_heading(short row)
{
	return host_map_searching() && row >= 0 && row < host_map.search_count &&
		host_map.search_rows[row].entry == NONE;
}

static int host_map_scroll_takes(void *data, short row)
{
	(void)data;
	return row >= 0 && row < host_map_row_count() && !host_map_is_heading(row);
}

static short host_map_first_selectable(void)
{
	short count = host_map_row_count();
	short row;

	for (row = 0; row < count; row++)
	{
		if (host_map_scroll_takes(NULL, row))
			return row;
	}
	return 0;
}

static void host_map_sync_mcc_browser(void)
{
	if (host_map.step == MAP_STEP_MAPS && !host_map_searching() && map_kind_mcc(host_map.kind))
	{
		struct mcc_map_browser *browser = &mcc_host_browsers[host_map.kind == MAP_KIND_MCC_SINGLEPLAYER];

		if (host_map.chosen >= 0 && host_map.chosen < browser->count)
			mcc_map_browser_select(browser, host_map.chosen);
	}
}

static void host_map_scroll_frame(struct menu_table_view *view)
{
	short count = host_map_row_count();
	short shown = view->shown;
	short focus;
	boolean take = view->focused != NONE || host_map.refocus;

	if (host_map_scroll.step != view->step)
		menu_scroll_init(&host_map_scroll, count, view->step, view->window);
	else
		menu_scroll_resize(&host_map_scroll, count, view->window);
	host_map_scroll.takes = host_map_scroll_takes;
	host_map_scroll.takes_data = NULL;
	if (host_map.refocus)
	{
		short target = host_map.refocus_target;
		short fit = (short)MAX(1, (short)(view->window / view->step));

		host_map.refocus = FALSE;
		if (count > 0)
		{
			target = (short)PIN(target, 0, count - 1);
			if (!host_map_scroll_takes(NULL, target))
				target = host_map_first_selectable();
			host_map_scroll.chosen = target;
			if (host_map.refocus_center)
				menu_scroll_to(&host_map_scroll, (float)MAX(0, target - fit / 2) * host_map_scroll.step);
			else
				menu_scroll_to(&host_map_scroll, 0.0f);
			menu_scroll_reveal(&host_map_scroll, target);
			host_map_scroll.offset = host_map_scroll.target;
		}
		else
		{
			host_map_scroll.chosen = MENU_SCROLL_NONE;
			host_map_scroll.offset = host_map_scroll.target = 0.0f;
		}
		host_map.refocus_center = FALSE;
		host_map_scroll_told = NONE;
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count && host_map_scroll_takes(NULL, view->want))
	{
		take = TRUE;
		menu_scroll_device(&host_map_scroll);
		host_map_scroll.chosen = view->want;
		menu_scroll_reveal(&host_map_scroll, view->want);
	}
	else if (view->focused != NONE && (short)(host_map.first + view->focused) != host_map_scroll_told &&
		host_map_scroll_takes(NULL, (short)(host_map.first + view->focused)))
	{
		host_map_scroll.chosen = (short)(host_map.first + view->focused);
	}
	menu_scroll_tick(&host_map_scroll, view->elapsed, !config_boolean("display.menu_smooth_scroll"));
	host_map_scroll.pointer_active = view->pointer >= 0.0f;
	if (host_map_scroll.pointer_active)
	{
		short was = host_map_scroll.chosen;

		host_map_scroll.pointer_y = view->pointer;
		menu_scroll_after_scroll(&host_map_scroll, host_map_scroll_takes, NULL);
		if (host_map_scroll.entered != MENU_SCROLL_NONE && view->pointer != host_map_scroll_pointer_was)
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		host_map_scroll.entered = MENU_SCROLL_NONE;
		if (host_map_scroll.chosen != was && host_map_scroll.chosen == host_map_scroll.hover &&
			view->pointer != host_map_scroll_pointer_was)
		{
			menu_scroll_reveal(&host_map_scroll, host_map_scroll.chosen);
		}
	}
	host_map_scroll_pointer_was = view->pointer;
	if (count && (host_map_scroll.chosen == MENU_SCROLL_NONE || !host_map_scroll_takes(NULL, host_map_scroll.chosen)))
		menu_scroll_step(&host_map_scroll, 1, host_map_scroll_takes, NULL);
	host_map.first = menu_scroll_first(&host_map_scroll);
	host_map.chosen = count ?
		(short)PIN(host_map_scroll.chosen != MENU_SCROLL_NONE ? host_map_scroll.chosen : 0, 0, count - 1) : 0;
	host_map.shown = shown;
	host_map_sync_mcc_browser();
	focus = (short)PIN(host_map.chosen - host_map.first, 0, MAX(0, shown - 1));
	host_map_scroll_told = (short)(host_map.first + focus);
	if (take && count > 0)
		view->focus = focus;
	view->count = count;
	view->first = host_map.first;
	view->chosen = count ? host_map.chosen : NONE;
	view->shift = menu_scroll_shift(&host_map_scroll);
	view->offset = host_map_scroll.offset;
	view->content = host_map_scroll.content;
}

static int host_map_scroll_step(short vertical)
{
	if (host_map_scroll.step <= 0.0f)
		return FALSE;
	menu_scroll_device(&host_map_scroll);
	menu_scroll_step(&host_map_scroll, vertical, host_map_scroll_takes, NULL);
	return TRUE;
}

static void host_map_scroll_wheel(float notches)
{
	if (host_map_scroll.step > 0.0f)
		menu_scroll_wheel(&host_map_scroll, notches, 1.0f);
}

static void host_map_scroll_to(float offset)
{
	if (host_map_scroll.step <= 0.0f)
		return;
	menu_scroll_to(&host_map_scroll, offset);
	host_map_scroll.offset = host_map_scroll.target;
}

/* ---- the row source "host_map.rows" */

static void host_map_opened(void)
{
	void *server = global_network_game_server_get();
	char const *const *names;
	short last_used = 0;
	short previous_kind = host_map.opened_once ? host_map.kind : map_list.kind;
	short xbox_count, initial_row;
	boolean campaign_first;

	/* (replaces mp_map_select_screen's "net server defer start") */
	if (server)
		network_game_server_pause_countdown(server, TRUE);
	host_map.hosting = server != NULL && !network_game_is_splitscreen_local();
	mcc_maps_rescan();
	custom_edition_maps_look_again();
	host_map.mcc_generation = mcc_maps_generation();
	host_map.map_count = ui_widget_port_multiplayer_maps(&names, &last_used);
	host_map.step = MAP_STEP_MAPS;
	host_map.level = 0;
	host_map.level_kind = MAP_KIND_SINGLEPLAYER;
	host_map.search[0] = 0;
	host_map.search_built[0] = 0;
	host_map.search_count = 0;
	host_map.search_matches = 0;

	xbox_count = xbox_multiplayer_map_count(host_map.map_count);
	host_map.kind = MAP_KIND_MULTIPLAYER;
	initial_row = last_used;
	if (last_used >= xbox_count && custom_edition_maps_count(FALSE) > 0)
	{
		host_map.kind = MAP_KIND_CUSTOM_MULTIPLAYER;
		initial_row = (short)(last_used - xbox_count);
	}
	campaign_first = multiplayer.campaign_first && host_map.hosting;
	if (campaign_first)
	{
		host_map.kind = MAP_KIND_SINGLEPLAYER;
		initial_row = 0;
	}
	multiplayer.campaign_first = FALSE;
	if (!campaign_first && map_kind_mcc(previous_kind) && host_map_tab_available(previous_kind))
	{
		boolean campaign = previous_kind == MAP_KIND_MCC_SINGLEPLAYER;

		host_map.kind = previous_kind;
		mcc_map_browser_open(&mcc_host_browsers[campaign], campaign);
		initial_row = mcc_host_browsers[campaign].chosen;
	}
	if (!host_map_tab_available(host_map.kind))
	{
		host_map.kind = MAP_KIND_MULTIPLAYER;
		initial_row = 0;
	}
	/* keep legacy map_list state synchronized */
	map_list.hosting = host_map.hosting;
	map_list.kind = host_map.kind;
	map_list.map_count = host_map.map_count;
	host_map.opened_once = TRUE;
	host_map.refocus = TRUE;
	host_map.refocus_center = TRUE;
	host_map.refocus_target = initial_row;
}

static void host_map_update(struct menu_table_view *view)
{
	short shown = view->shown;
	short focused = view->focused;
	short count;

	/* if maps were rescanned while open (e.g. GAME DATA), refresh MCC views */
	if (host_map.mcc_generation != mcc_maps_generation())
	{
		host_map.mcc_generation = mcc_maps_generation();
		if (map_kind_mcc(host_map.kind))
		{
			boolean campaign = host_map.kind == MAP_KIND_MCC_SINGLEPLAYER;

			mcc_map_browser_open(&mcc_host_browsers[campaign], campaign);
		}
		if (!host_map_tab_available(host_map.kind))
		{
			host_map.kind = MAP_KIND_MULTIPLAYER;
			host_map.refocus = TRUE;
			host_map.refocus_target = 0;
		}
		host_map.search_built[0] = 0;
	}
	if (host_map_searching() && strcmp(host_map.search, host_map.search_built))
		host_map_search_rebuild();
	if (view->step > 0.0f)
	{
		host_map_scroll_frame(view);
		return;
	}
	/* touchscreen / row-scroll fallback */
	count = host_map_row_count();
	host_map.shown = shown;
	if (host_map.refocus && shown > 0)
	{
		short target = count ? (short)PIN(host_map.refocus_target, 0, count - 1) : 0;

		host_map.refocus = FALSE;
		if (count && !host_map_scroll_takes(NULL, target))
			target = host_map_first_selectable();
		host_map.chosen = target;
		host_map.first = host_map.refocus_center ?
			(short)PIN(target - shown / 2, 0, MAX(0, count - shown)) :
			(short)PIN(target, 0, MAX(0, count - shown));
		host_map.refocus_center = FALSE;
		if (count > 0)
		{
			focused = (short)(host_map.chosen - host_map.first);
			view->focus = focused;
		}
	}
	else if (view->want != NONE && view->want >= 0 && view->want < count && shown > 0)
	{
		host_map.first = (short)PIN(host_map.first, view->want - shown + 1, view->want);
		focused = (short)(view->want - host_map.first);
		view->focus = focused;
	}
	if (focused != NONE && focused == shown - 1 && host_map.first + shown < count && list_scrolls_at_end())
	{
		host_map.first++;
		view->focus = --focused;
	}
	else if (focused == 0 && host_map.first > 0 && list_scrolls_at_end())
	{
		host_map.first--;
		view->focus = ++focused;
	}
	host_map.first = (short)PIN(host_map.first, 0, MAX(0, count - shown));
	if (focused != NONE && !view->hover && host_map_is_heading((short)(host_map.first + focused)))
	{
		short step = (short)(host_map.first + focused) < host_map.chosen ? -1 : 1;
		short next = (short)(host_map.first + focused + step);

		if (next >= 0 && next < count && !host_map_is_heading(next))
		{
			host_map.first = (short)PIN(host_map.first, next - shown + 1, next);
			focused = (short)(next - host_map.first);
			view->focus = focused;
		}
	}
	if (focused != NONE && host_map.first + focused < count && !host_map_is_heading((short)(host_map.first + focused)))
		host_map.chosen = (short)(host_map.first + focused);
	host_map.chosen = count ? (short)PIN(host_map.chosen, 0, count - 1) : 0;
	if (count && host_map_is_heading(host_map.chosen))
		host_map.chosen = host_map_first_selectable();
	host_map_sync_mcc_browser();
	view->count = count;
	view->first = host_map.first;
	view->chosen = count ? host_map.chosen : NONE;
}

static int host_map_heading(short index, unsigned short *words, short size)
{
	if (!host_map_is_heading(index))
		return FALSE;
	halo_menus_utf16(host_map_kind_heading(host_map.search_rows[index].kind), words, size);
	return TRUE;
}

static void host_map_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	short kind, entry;
	boolean from_search;

	(void)focused;
	if (index < 0 || index >= host_map_row_count() || host_map_is_heading(index))
		return;
	if (host_map.step == MAP_STEP_DIFFICULTIES)
	{
		if (!strcmp(column, "name"))
		{
			wchar_t text[ROW_TEXT_LENGTH];

			map_difficulty_text(index, text);
			ustrncpy((wchar_t *)cell->text, text, MENU_TABLE_TEXT_LENGTH - 1);
			cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
		}
		return;
	}
	from_search = host_map_searching();
	kind = from_search ? host_map.search_rows[index].kind : host_map.kind;
	entry = from_search ? host_map.search_rows[index].entry : index;
	if (!strcmp(column, "name"))
	{
		wchar_t text[ROW_TEXT_LENGTH];

		host_map_item_name(kind, entry, from_search, text, ROW_TEXT_LENGTH);
		ustrncpy((wchar_t *)cell->text, text, MENU_TABLE_TEXT_LENGTH - 1);
		cell->text[MENU_TABLE_TEXT_LENGTH - 1] = 0;
	}
	else if (!strcmp(column, "info"))
	{
		char info[64];

		info[0] = 0;
		if (kind == MAP_KIND_MULTIPLAYER)
		{
			wchar_t const *desc = host_map_item_description(kind, entry, from_search);

			host_map_extract_players(desc, info, sizeof(info));
		}
		else if (kind == MAP_KIND_CUSTOM_MULTIPLAYER || kind == MAP_KIND_CUSTOM_SINGLEPLAYER)
		{
			short display = map_kind_display_index(kind, entry);
			wchar_t const *desc = host_map_item_description(kind, entry, from_search);

			if (custom_edition_maps_stock(display))
				snprintf(info, sizeof(info), "VANILLA");
			else if (!host_map_extract_players(desc, info, sizeof(info)))
				snprintf(info, sizeof(info), "CUSTOM");
		}
		else if (kind == MAP_KIND_SINGLEPLAYER)
		{
			snprintf(info, sizeof(info), "MISSION %d", (int)(entry + 1));
		}
		else if (map_kind_mcc(kind))
		{
			if (!from_search)
			{
				struct mcc_map_browser const *browser = &mcc_host_browsers[kind == MAP_KIND_MCC_SINGLEPLAYER];
				short mcc_index = mcc_map_browser_index(browser, entry);

				if (mcc_index == NONE)
				{
					short folder_maps = mcc_map_browser_folder_count(browser, entry);

					if (folder_maps > 0)
						snprintf(info, sizeof(info), "%d %s \xE2\x80\xBA", (int)folder_maps,
							folder_maps == 1 ? "MAP" : "MAPS");
					else
						snprintf(info, sizeof(info), "FOLDER \xE2\x80\xBA");
				}
				else
					snprintf(info, sizeof(info), "MCC");
			}
			else
				snprintf(info, sizeof(info), "MCC");
		}
		if (info[0])
			halo_menus_utf16(info, cell->text, MENU_TABLE_TEXT_LENGTH);
	}
}

struct menu_table_source const pc_menu_host_map_source =
{
	host_map_update, host_map_heading, host_map_cell, host_map_opened, NULL,
	host_map_scroll_step, host_map_scroll_wheel, host_map_scroll_to, NULL, NULL
};

/* ---- bindings ("host_map.<name>") */

/* Resolve what item the preview panel should display right now.
Returns FALSE if there is nothing valid to preview (empty list). */
static boolean host_map_preview_target(short *out_kind, short *out_entry, boolean *out_from_search)
{
	short count = host_map_row_count();

	if (host_map.step == MAP_STEP_DIFFICULTIES)
	{
		*out_kind = host_map.level_kind;
		*out_entry = host_map.level;
		*out_from_search = host_map.level_kind == MAP_KIND_MCC_SINGLEPLAYER;
		return TRUE;
	}
	if (count <= 0 || host_map.chosen < 0 || host_map.chosen >= count || host_map_is_heading(host_map.chosen))
		return FALSE;
	*out_from_search = host_map_searching();
	*out_kind = *out_from_search ? host_map.search_rows[host_map.chosen].kind : host_map.kind;
	*out_entry = *out_from_search ? host_map.search_rows[host_map.chosen].entry : host_map.chosen;
	return TRUE;
}

int pc_menu_host_map_value(char const *name, char *value, unsigned long size)
{
	short preview_kind = MAP_KIND_MULTIPLAYER, preview_entry = 0;
	boolean preview_search = FALSE;
	boolean has_preview;

	if (!value || !size)
		return 0;
	value[0] = 0;
	if (!strcmp(name, "host_map.title"))
	{
		snprintf(value, size, "%s", host_map.step == MAP_STEP_DIFFICULTIES ? "SELECT DIFFICULTY" : "SELECT MAP");
		return 1;
	}
	if (!strcmp(name, "host_map.count"))
	{
		if (host_map.step == MAP_STEP_DIFFICULTIES)
			snprintf(value, size, "%d DIFFICULTIES", (int)NUMBER_OF_GAME_DIFFICULTY_LEVELS);
		else if (host_map_searching())
			snprintf(value, size, "%d %s", (int)host_map.search_matches,
				host_map.search_matches == 1 ? "MATCH" : "MATCHES");
		else if (map_kind_mcc(host_map.kind))
		{
			struct mcc_map_browser const *browser = &mcc_host_browsers[host_map.kind == MAP_KIND_MCC_SINGLEPLAYER];
			short count = browser->count;

			if (browser->package[0])
				snprintf(value, size, "%s \xC2\xB7 %d %s", browser->package, (int)count,
					count == 1 ? "MAP" : "MAPS");
			else
				snprintf(value, size, "%d %s", (int)count, count == 1 ? "ITEM" : "ITEMS");
		}
		else
		{
			short count = map_kind_count(host_map.kind, host_map.map_count);
			boolean sp = map_kind_singleplayer(host_map.kind);

			snprintf(value, size, "%d %s", (int)count,
				sp ? (count == 1 ? "MISSION" : "MISSIONS") : (count == 1 ? "MAP" : "MAPS"));
		}
		return value[0] != 0;
	}
	if (!strcmp(name, "host_map.search"))
	{
		snprintf(value, size, "%s", host_map.search);
		return value[0] != 0;
	}
	if (!strcmp(name, "host_map.searched"))
		return host_map_searching() ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.searchable"))
		return host_map.step == MAP_STEP_MAPS ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.tabs"))
		return host_map.step == MAP_STEP_MAPS ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.tab"))
	{
		snprintf(value, size, "%s", host_map_tab_id(host_map.kind));
		return 1;
	}
	if (!strcmp(name, "host_map.hosting"))
		return host_map.hosting ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.has_custom_mp"))
		return host_map_tab_available(MAP_KIND_CUSTOM_MULTIPLAYER) ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.has_mcc_mp"))
		return host_map_tab_available(MAP_KIND_MCC_MULTIPLAYER) ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.has_custom_sp"))
		return host_map_tab_available(MAP_KIND_CUSTOM_SINGLEPLAYER) ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.has_mcc_sp"))
		return host_map_tab_available(MAP_KIND_MCC_SINGLEPLAYER) ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.empty"))
	{
		snprintf(value, size, "%s", host_map_searching() ?
			"No maps match your search." : "No maps found in this category.");
		return 1;
	}

	has_preview = host_map_preview_target(&preview_kind, &preview_entry, &preview_search);
	if (!strcmp(name, "host_map.can_select"))
		return has_preview ? (snprintf(value, size, "1"), 1) : 0;
	if (!strcmp(name, "host_map.accept"))
	{
		if (host_map.step == MAP_STEP_DIFFICULTIES)
			snprintf(value, size, "SELECT");
		else if (has_preview && map_kind_mcc(preview_kind) && !preview_search &&
			mcc_map_browser_index(&mcc_host_browsers[preview_kind == MAP_KIND_MCC_SINGLEPLAYER], preview_entry) == NONE)
			snprintf(value, size, "OPEN");
		else
			snprintf(value, size, "OK");
		return 1;
	}
	if (!has_preview)
		return 0;

	if (!strcmp(name, "host_map.picture.mission"))
	{
		if (preview_kind == MAP_KIND_SINGLEPLAYER)
		{
			snprintf(value, size, "%d", (int)preview_entry);
			return 1;
		}
		return 0;
	}
	if (!strcmp(name, "host_map.picture.map"))
	{
		if (preview_kind == MAP_KIND_SINGLEPLAYER)
			return 0;
		if (preview_kind == MAP_KIND_MULTIPLAYER)
		{
			snprintf(value, size, "%d", (int)preview_entry);
			return 1;
		}
		if (preview_kind == MAP_KIND_CUSTOM_MULTIPLAYER || preview_kind == MAP_KIND_CUSTOM_SINGLEPLAYER)
		{
			snprintf(value, size, "%d", (int)map_kind_display_index(preview_kind, preview_entry));
			return 1;
		}
		if (map_kind_mcc(preview_kind))
		{
			short mcc_index = preview_search ? preview_entry :
				mcc_map_browser_index(&mcc_host_browsers[preview_kind == MAP_KIND_MCC_SINGLEPLAYER], preview_entry);

			if (mcc_index != NONE)
			{
				snprintf(value, size, "%d", (int)(MCC_MAPS_FIRST_DISPLAY_INDEX + mcc_index));
				return 1;
			}
		}
		return 0;
	}
	if (!strcmp(name, "host_map.panel.name"))
	{
		wchar_t wide[ROW_TEXT_LENGTH];

		host_map_item_name(preview_kind, preview_entry, preview_search, wide, ROW_TEXT_LENGTH);
		host_map_wide_to_utf8(wide, value, size, FALSE);
		return value[0] != 0;
	}
	if (!strcmp(name, "host_map.panel.meta"))
	{
		if (host_map.step == MAP_STEP_DIFFICULTIES)
		{
			wchar_t diff[ROW_TEXT_LENGTH];
			char diff_utf8[64];

			map_difficulty_text(host_map.chosen, diff);
			host_map_wide_to_utf8(diff, diff_utf8, sizeof(diff_utf8), FALSE);
			snprintf(value, size, "CO-OP \xC2\xB7 %s", diff_utf8);
			return 1;
		}
		if (map_kind_mcc(preview_kind) && !preview_search)
		{
			struct mcc_map_browser const *browser = &mcc_host_browsers[preview_kind == MAP_KIND_MCC_SINGLEPLAYER];
			short mcc_index = mcc_map_browser_index(browser, preview_entry);

			if (mcc_index == NONE)
			{
				short folder_maps = mcc_map_browser_folder_count(browser, preview_entry);

				if (folder_maps > 0)
					snprintf(value, size, "MCC FOLDER \xC2\xB7 %d %s", (int)folder_maps,
						folder_maps == 1 ? "MAP" : "MAPS");
				else
					snprintf(value, size, "MCC FOLDER");
				return 1;
			}
			snprintf(value, size, "%s", preview_kind == MAP_KIND_MCC_SINGLEPLAYER ?
				"MCC CAMPAIGN \xC2\xB7 CO-OP" : "MCC MULTIPLAYER");
			return 1;
		}
		if (preview_kind == MAP_KIND_CUSTOM_MULTIPLAYER || preview_kind == MAP_KIND_CUSTOM_SINGLEPLAYER)
		{
			short display = map_kind_display_index(preview_kind, preview_entry);

			snprintf(value, size, "%s", custom_edition_maps_stock(display) ? "HALO PC MAP" :
				preview_kind == MAP_KIND_CUSTOM_SINGLEPLAYER ? "CUSTOM CAMPAIGN \xC2\xB7 CO-OP" :
				"CUSTOM EDITION");
			return 1;
		}
		if (preview_kind == MAP_KIND_SINGLEPLAYER)
		{
			snprintf(value, size, "MISSION %d \xC2\xB7 ONLINE CO-OP", (int)(preview_entry + 1));
			return 1;
		}
		if (map_kind_mcc(preview_kind))
		{
			snprintf(value, size, "%s", preview_kind == MAP_KIND_MCC_SINGLEPLAYER ?
				"MCC CAMPAIGN \xC2\xB7 CO-OP" : "MCC MULTIPLAYER");
			return 1;
		}
		return 0;
	}
	if (!strcmp(name, "host_map.panel.description"))
	{
		if (map_kind_mcc(preview_kind) && !preview_search &&
			mcc_map_browser_index(&mcc_host_browsers[preview_kind == MAP_KIND_MCC_SINGLEPLAYER], preview_entry) == NONE)
		{
			snprintf(value, size, "Open folder to choose a map.");
			return 1;
		}
		{
			wchar_t const *desc = host_map_item_description(preview_kind, preview_entry, preview_search);

			if (desc)
				host_map_wide_to_utf8(desc, value, size, TRUE);
		}
		return value[0] != 0;
	}
	return 0;
}

void pc_menu_host_map_search_set(char const *text)
{
	char cleaned[HOST_MAP_SEARCH_LENGTH];

	snprintf(cleaned, sizeof(cleaned), "%s", text ? text : "");
	if (!strcmp(host_map.search, cleaned))
		return;
	snprintf(host_map.search, sizeof(host_map.search), "%s", cleaned);
	host_map_search_rebuild();
	host_map.refocus = TRUE;
	host_map.refocus_center = FALSE;
	host_map.refocus_target = host_map_first_selectable();
}

/* ---- actions ("host_map <what>") */

static short host_map_action_index(short row)
{
	if (row == NONE)
		return host_map.chosen;
	if (!ui_widget_port_hover_focused() && !ui_widget_port_touch_menus() &&
		(host_map.chosen < host_map.first || host_map.chosen >= host_map.first + host_map.shown))
	{
		return host_map.chosen;
	}
	return (short)(host_map.first + row);
}

static boolean host_map_switch_tab(short kind)
{
	if (!host_map_tab_available(kind))
		return FALSE;
	if (host_map.search[0])
	{
		host_map.search[0] = 0;
		host_map.search_built[0] = 0;
		host_map.search_count = 0;
		host_map.search_matches = 0;
		host_map.refocus = TRUE;
	}
	if (host_map.kind != kind || host_map.step != MAP_STEP_MAPS)
	{
		host_map.kind = kind;
		map_list.kind = kind;
		host_map.step = MAP_STEP_MAPS;
		host_map.refocus = TRUE;
		host_map.refocus_center = FALSE;
		if (map_kind_mcc(kind))
		{
			boolean campaign = kind == MAP_KIND_MCC_SINGLEPLAYER;

			mcc_map_browser_open(&mcc_host_browsers[campaign], campaign);
			host_map.refocus_target = mcc_host_browsers[campaign].chosen;
		}
		else
			host_map.refocus_target = 0;
	}
	return TRUE;
}

int pc_menu_host_map_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted)
{
	boolean widget_deleted = FALSE;

	*deleted = FALSE;
	if (!strncmp(name, "host_map tab ", 13))
	{
		char const *id = name + 13;

		if (!strcmp(id, "multiplayer")) return host_map_switch_tab(MAP_KIND_MULTIPLAYER);
		if (!strcmp(id, "custom_mp")) return host_map_switch_tab(MAP_KIND_CUSTOM_MULTIPLAYER);
		if (!strcmp(id, "mcc_mp")) return host_map_switch_tab(MAP_KIND_MCC_MULTIPLAYER);
		if (!strcmp(id, "campaign")) return host_map_switch_tab(MAP_KIND_SINGLEPLAYER);
		if (!strcmp(id, "custom_sp")) return host_map_switch_tab(MAP_KIND_CUSTOM_SINGLEPLAYER);
		if (!strcmp(id, "mcc_sp")) return host_map_switch_tab(MAP_KIND_MCC_SINGLEPLAYER);
		return FALSE;
	}
	if (!strcmp(name, "host_map back"))
	{
		if (host_map.step == MAP_STEP_DIFFICULTIES)
		{
			host_map.step = MAP_STEP_MAPS;
			host_map.refocus = TRUE;
			host_map.refocus_center = TRUE;
			if (host_map_searching())
				host_map.refocus_target = host_map.level_row;
			else if (map_kind_mcc(host_map.kind))
				host_map.refocus_target = mcc_host_browsers[host_map.kind == MAP_KIND_MCC_SINGLEPLAYER].chosen;
			else
				host_map.refocus_target = host_map.level;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		if (host_map.search[0])
		{
			host_map.search[0] = 0;
			host_map.search_built[0] = 0;
			host_map.search_count = 0;
			host_map.search_matches = 0;
			host_map.refocus = TRUE;
			host_map.refocus_center = FALSE;
			host_map.refocus_target = 0;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		if (map_kind_mcc(host_map.kind) &&
			mcc_map_browser_back(&mcc_host_browsers[host_map.kind == MAP_KIND_MCC_SINGLEPLAYER]))
		{
			host_map.refocus = TRUE;
			host_map.refocus_center = TRUE;
			host_map.refocus_target = mcc_host_browsers[host_map.kind == MAP_KIND_MCC_SINGLEPLAYER].chosen;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		host_map.picker = FALSE;
		host_map.picker_from_lobby = FALSE;
		menu_tags_back(widget, event, &widget_deleted);
		*deleted = widget_deleted;
		return TRUE;
	}
	if (!strcmp(name, "host_map select"))
	{
		short index = host_map_action_index(row);
		short count = host_map_row_count();

		if (index < 0 || index >= count || host_map_is_heading(index))
			return campaign_fail();
		if (host_map.step == MAP_STEP_DIFFICULTIES)
		{
			char const *level_name;

			if (host_map.level_kind == MAP_KIND_MCC_SINGLEPLAYER)
			{
				level_name = mcc_maps_level_name(host_map.level);
				if (!level_name || !ui_widget_port_mcc_cooperative_level_choose(level_name, index))
					return campaign_fail();
			}
			else
			{
				level_name = host_map.level_kind == MAP_KIND_SINGLEPLAYER ?
					main_get_solo_level_name(host_map.level) :
					custom_map_level_name(host_map.level_kind, host_map.level);
				if (!level_name || !ui_widget_port_cooperative_level_choose(level_name, index))
					return campaign_fail();
			}
			if (host_map.picker)
			{
				boolean from_lobby = host_map.picker_from_lobby;

				host_map.picker = FALSE;
				host_map.picker_from_lobby = FALSE;
				if (!from_lobby)
					host_setup_picker_returned_map();
				ui_play_audio_feedback_sound(SOUND_FORWARD);
				menu_tags_back(widget, event, &widget_deleted);
			}
			else
				menu_tags_open(widget, event, HOST_MAP_SERVER_SETUP_SCREEN, &widget_deleted);
			*deleted = widget_deleted;
			return TRUE;
		}
		{
			boolean from_search = host_map_searching();
			short item_kind = from_search ? host_map.search_rows[index].kind : host_map.kind;
			short item_entry = from_search ? host_map.search_rows[index].entry : index;

			if (item_kind == MAP_KIND_MULTIPLAYER)
			{
				boolean was_coop = hosting_cooperative();

				if (!ui_widget_port_multiplayer_map_choose(item_entry))
					return campaign_fail();
				if (host_map.picker)
				{
					if (was_coop)
					{
						long gametypes[MAXIMUM_GAMETYPES];
						short last_gt = 0;
						short gt_count = ui_widget_port_gametypes(gametypes, MAXIMUM_GAMETYPES, &last_gt);

						if (gt_count > 0)
							ui_widget_port_gametype_choose(gametypes[PIN(last_gt, 0, gt_count - 1)]);
					}
					{
						boolean from_lobby = host_map.picker_from_lobby;

						host_map.picker = FALSE;
						host_map.picker_from_lobby = FALSE;
						if (!from_lobby)
							host_setup_picker_returned_map();
						ui_play_audio_feedback_sound(SOUND_FORWARD);
						menu_tags_back(widget, event, &widget_deleted);
					}
				}
				else
					menu_tags_open(widget, event, HOST_MAP_GAMETYPE_SCREEN, &widget_deleted);
				*deleted = widget_deleted;
				return TRUE;
			}
			if (item_kind == MAP_KIND_CUSTOM_MULTIPLAYER)
			{
				short full_index = (short)(xbox_multiplayer_map_count(host_map.map_count) + item_entry);
				boolean was_coop = hosting_cooperative();

				if (!ui_widget_port_multiplayer_map_choose(full_index))
					return campaign_fail();
				if (host_map.picker)
				{
					if (was_coop)
					{
						long gametypes[MAXIMUM_GAMETYPES];
						short last_gt = 0;
						short gt_count = ui_widget_port_gametypes(gametypes, MAXIMUM_GAMETYPES, &last_gt);

						if (gt_count > 0)
							ui_widget_port_gametype_choose(gametypes[PIN(last_gt, 0, gt_count - 1)]);
					}
					{
						boolean from_lobby = host_map.picker_from_lobby;

						host_map.picker = FALSE;
						host_map.picker_from_lobby = FALSE;
						if (!from_lobby)
							host_setup_picker_returned_map();
						ui_play_audio_feedback_sound(SOUND_FORWARD);
						menu_tags_back(widget, event, &widget_deleted);
					}
				}
				else
					menu_tags_open(widget, event, HOST_MAP_GAMETYPE_SCREEN, &widget_deleted);
				*deleted = widget_deleted;
				return TRUE;
			}
			if (map_kind_mcc(item_kind))
			{
				short mcc_index;
				char const *level_name;

				if (!from_search)
				{
					struct mcc_map_browser *browser = &mcc_host_browsers[item_kind == MAP_KIND_MCC_SINGLEPLAYER];

					if (mcc_map_browser_enter(browser, item_entry))
					{
						host_map.refocus = TRUE;
						host_map.refocus_center = FALSE;
						host_map.refocus_target = browser->chosen;
						ui_play_audio_feedback_sound(SOUND_FORWARD);
						return TRUE;
					}
					mcc_map_browser_select(browser, item_entry);
					mcc_index = mcc_map_browser_index(browser, item_entry);
				}
				else
					mcc_index = item_entry;
				level_name = mcc_maps_level_name(mcc_index);
				if (!level_name)
					return campaign_fail();
				if (!mcc_maps_campaign(mcc_index))
				{
					boolean was_coop = hosting_cooperative();

					if (!ui_widget_port_mcc_multiplayer_map_choose(level_name))
						return campaign_fail();
					if (host_map.picker)
					{
						if (was_coop)
						{
							long gametypes[MAXIMUM_GAMETYPES];
							short last_gt = 0;
							short gt_count = ui_widget_port_gametypes(gametypes, MAXIMUM_GAMETYPES, &last_gt);

							if (gt_count > 0)
								ui_widget_port_gametype_choose(gametypes[PIN(last_gt, 0, gt_count - 1)]);
						}
						{
							boolean from_lobby = host_map.picker_from_lobby;

							host_map.picker = FALSE;
							host_map.picker_from_lobby = FALSE;
							if (!from_lobby)
								host_setup_picker_returned_map();
							ui_play_audio_feedback_sound(SOUND_FORWARD);
							menu_tags_back(widget, event, &widget_deleted);
						}
					}
					else
						menu_tags_open(widget, event, HOST_MAP_GAMETYPE_SCREEN, &widget_deleted);
					*deleted = widget_deleted;
					return TRUE;
				}
				if (!host_map.hosting)
					return campaign_fail();
				host_map.level_kind = MAP_KIND_MCC_SINGLEPLAYER;
				host_map.level = mcc_index;
				host_map.level_row = index;
				host_map.step = MAP_STEP_DIFFICULTIES;
				host_map.refocus = TRUE;
				host_map.refocus_center = FALSE;
				host_map.refocus_target = (short)PIN(main_get_difficulty(), 0, NUMBER_OF_GAME_DIFFICULTY_LEVELS - 1);
				ui_play_audio_feedback_sound(SOUND_FORWARD);
				return TRUE;
			}
			/* Stock Campaign or Custom Campaign -> choose difficulty */
			if (!host_map.hosting)
				return campaign_fail();
			host_map.level_kind = item_kind;
			host_map.level = item_entry;
			host_map.level_row = index;
			host_map.step = MAP_STEP_DIFFICULTIES;
			host_map.refocus = TRUE;
			host_map.refocus_center = FALSE;
			host_map.refocus_target = (short)PIN(main_get_difficulty(), 0, NUMBER_OF_GAME_DIFFICULTY_LEVELS - 1);
			ui_play_audio_feedback_sound(SOUND_FORWARD);
			return TRUE;
		}
	}
	return FALSE;
}
