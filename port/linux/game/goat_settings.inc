/* ---------- GOAT Settings (display.goat_menus; screens/goat_settings.xml,
docs/menu_screens.md's "GOAT Settings")

Included by menu_functions.c, after Settings' search (settings_search_menu.inc),
whose helpers it uses. While display.goat_menus is on, the hand-written screen
goat_settings takes the place of Settings' first tab (menu_screen.c's
screen_places): one screen whose tabs gather Settings' own rows. Each tab is a
screen of the model's of kind "goat" (model/goat_settings.xml, written by
tools/port_settings.py's GOAT_TABS): its sections' titles, and its rows each a
page's screen (open) and a row's key there (kind "ref"), or a link of its own
(kind "link": its label and the screen it opens), or a page's every action
(kind "bind": goat_bind.inc's rows, beside the row that opens that page). A ref row is the page's own
row: its label, help, choices or slider, and the conditions that show and
enable it, read from its page's screen as that page reads them
(settings_condition with settings_search.condition_screen). A row its page
hides is not listed; a row its page does not enable is shown dimmed.

Left and right step a choice or a slider, A steps a choice (past its last
value to its first) or opens the row's page (a link's own screen); each
change is kept as the pages keep theirs (settings_pending), the header saying
how many. A page opened from here has the changes kept as it opened, and
coming back puts back those it did not write. Y (APPLY) writes them, as a
page's OK does, the profile edited still; B lets go of them and leaves
Settings, as Settings' Cancel does, but with changes waiting it asks first
(screens/goat_leave.xml: SAVE, DISCARD or CANCEL). An APPLY that changes the
display asks KEEP or REVERT over it (goat_keep_revert.inc). CHANGES (View)
opens the changes waiting as rows (the row source goat.changes,
screens/goat_changes.xml): A lets go of one, REVERT ALL and SAVE ALL ask
first (screens/goat_revert_all.xml, screens/goat_save_all.xml). */

/* (menu_tags.c's: a screen opened from a widget, and the history's last
gone back to) */
boolean menu_tags_open(struct widget_instance *widget, struct event_record *event, char const *screen,
	boolean *deleted);
void menu_tags_back(struct widget_instance *widget, struct event_record *event, boolean *deleted);

#define GOAT_TAB_COUNT 7
#define GOAT_MAXIMUM_ROWS 224
/* (a choice drawn as a bar: of this many values at least, numbers) */
#define GOAT_BAR_LEAST 5
/* (a row that opens a page: its value "›") */
#define GOAT_OPENS "\342\200\272"

/* (the notices: goat_notice.inc words them, the hooks at this file's end) */
#include "goat_notice.inc"
struct goat_row;
static void goat_notice_clear(void);
static void goat_notice_migrated(void);
static boolean goat_not_saved_stay(void);
static boolean goat_notice_value(char const *name, char *value, unsigned long size);
static void goat_notice_help_first(char *value, unsigned long size);
static void goat_help_more(struct goat_row const *listed, char *value, unsigned long size);
/* (port_config.h's: whether config.toml sets a setting, why its last write
failed, and the settings this start carried over from an older version's) */
int config_is_set(char const *name);
int config_write_error(void);
int config_migrations_total(void);
int config_migration(int index, char const **name, char const **why);

/* the tabs, by their ids (the tab bar's, screens/goat_settings.xml's): the
first PINNED (the rows pinned, goat_pins), each other the model's screen
goat/<id> */
#define GOAT_TAB_PINNED 0
static char const *const goat_tab_ids[GOAT_TAB_COUNT] =
{
	"pinned", "display", "graphics", "audio", "controls", "gameplay", "system"
};

/* a row of the table: a section's heading (row NULL), or a page's row and
the page's screen it is read from (a link's own, its tab's screen) */
struct goat_row
{
	struct halo_menu_model_screen const *page;
	struct halo_menu_model_row const *row;
	char const *heading;
	/* (a bind row's: what it is, GOAT_BIND_NONE for another row, and its
	action, 1 on: goat_bind.inc) */
	short bind_kind, bind;
};

static struct
{
	short tab;
	struct goat_row rows[GOAT_MAXIMUM_ROWS];
	short count, first, chosen;
	/* (the tab opened afresh: the focus on its first row) */
	boolean refocus;
	/* (a page opened from here, and what was kept as it opened: the changes,
	each its setting's own value then, and the profile edited) */
	boolean away;
	struct settings_pending kept[SETTINGS_PENDING_COUNT];
	char kept_stored[SETTINGS_PENDING_COUNT][80];
	short kept_count;
	long profile_index;
	/* (the changes' table, screens/goat_changes.xml: its first row and the
	one chosen) */
	short changes_first, changes_chosen;
} goat;

/* whether the hand-written screen takes Settings' place (menu_screen.c's
screen_places) */
int pc_menu_goat_takes(void)
{
	return config_boolean("display.goat_menus");
}

/* the model's screen of the name, NULL if it has none */
static struct halo_menu_model_screen const *goat_model_screen(char const *name)
{
	struct halo_menu_model const *model = menu_engine_model();
	long index;

	for (index = 0; model && name && index < model->screen_count; index++)
	{
		if (!strcmp(model->screens[index].name, name))
			return &model->screens[index];
	}
	return NULL;
}

/* whether a model's row's condition holds (when=, enabled=), its terms of
another row's value read from its page's screen, as Settings' search reads
them */
static boolean goat_model_condition(struct halo_menu_model_screen const *screen, char const *condition)
{
	boolean holds;

	if (!condition || !*condition)
		return TRUE;
	settings_search.condition_screen = screen;
	holds = settings_condition(NULL, condition);
	settings_search.condition_screen = NULL;
	return holds;
}

/* a page's row of the key that its page shows (the first, a platform's or
an add-on's each a row of its own), NULL if none is (or the page is a
profile's and none is edited) */
static struct halo_menu_model_row const *goat_model_row(struct halo_menu_model_screen const *screen,
	char const *key)
{
	struct halo_menu_model const *model = menu_engine_model();
	long index;

	if (!model || !screen || !key || (screen->profile && !player_ui_get_edit_player_profile()))
		return NULL;
	for (index = 0; index < screen->row_count; index++)
	{
		struct halo_menu_model_row const *row = &model->rows[screen->first_row + index];

		if (row->key && !strcmp(row->key, key) && goat_model_condition(screen, row->when))
			return row;
	}
	return NULL;
}

static boolean goat_row_heading(short index)
{
	return index >= 0 && index < goat.count && !goat.rows[index].row;
}

static struct goat_row const *goat_row_at(short index)
{
	return index >= 0 && index < goat.count && goat.rows[index].row ? &goat.rows[index] : NULL;
}

/* whether a row is dimmed: its page does not enable it */
static boolean goat_row_dimmed(struct goat_row const *listed)
{
	return listed->row->enabled && !goat_model_condition(listed->page, listed->row->enabled);
}

/* a choice row's setting (NULL: none, or not a choice), and its value's
index among the setting's values (NONE: none of them) */
static short goat_choice_index(struct goat_row const *listed, struct pc_menu_setting **setting)
{
	char value[96];
	short index;

	*setting = strcmp(listed->row->kind, "choice") ? NULL : settings_row_setting(listed->row);
	if (!*setting || !settings_value(listed->row->setting, value, sizeof(value)))
		return NONE;
	for (index = 0; index < (*setting)->value_count; index++)
	{
		if (settings_values_same((*setting)->values[index], value))
			return index;
	}
	return NONE;
}

/* the slider of a slider row, NULL for another */
static struct settings_slider const *goat_slider(struct goat_row const *listed)
{
	return strcmp(listed->row->kind, "slider") ? NULL : settings_slider_made(listed->row);
}

/* the screen A opens for a row (UTF-8 name, the menus' files'): a link's
own; a row that is not a choice or a slider, its page, unless the page is a
tab (this screen's place, or a tab of Settings' own); NULL for none */
static char const *goat_row_page(struct goat_row const *listed)
{
	struct pc_menu_setting *setting;

	if (!strcmp(listed->row->kind, "link"))
		return listed->row->open;
	goat_choice_index(listed, &setting);
	if (setting || goat_slider(listed))
		return NULL;
	if (listed->page->layout && !strcmp(listed->page->layout, "tab"))
		return NULL;
	return listed->page->name;
}

/* ---- the rows pinned: display.menu_pins, their ids ("<page>:<key>": the
row's page's screen, the row's key there) split by spaces, in the order they
were pinned, written as a row is pinned (a pin waits for no APPLY). PINNED
lists them, shown only while one is pinned (goat.pins); while PINNED is the
tab its rows are held as they were as it was opened, so a row unpinned there
keeps its place, its mark hollow, until another tab is chosen */
#define GOAT_PINS 32
#define GOAT_PIN_LENGTH 192

static struct
{
	char pinned[GOAT_PINS][GOAT_PIN_LENGTH];
	short pinned_count;
	char held[GOAT_PINS][GOAT_PIN_LENGTH];
	short held_count;
	boolean holding;
	/* (display.menu_pins read as config_changes was this) */
	boolean known;
	unsigned long changes;
} goat_pins;

/* a row's pin id, FALSE for a row that has none (a link of the tab's own,
with no key) */
static boolean goat_pin_id(struct goat_row const *listed, char *id, unsigned int size)
{
	if (!listed || !listed->page || !listed->page->name || !listed->row->key)
		return FALSE;
	return snprintf(id, size, "%s:%s", listed->page->name, listed->row->key) < (int)size;
}

static boolean goat_pins_has(char const *id)
{
	short index;

	for (index = 0; index < goat_pins.pinned_count; index++)
	{
		if (!strcmp(goat_pins.pinned[index], id))
			return TRUE;
	}
	return FALSE;
}

/* display.menu_pins read again when a setting has been written since */
static void goat_pins_read(void)
{
	char const *text;

	if (goat_pins.known && goat_pins.changes == config_changes())
		return;
	goat_pins.known = TRUE;
	goat_pins.changes = config_changes();
	goat_pins.pinned_count = 0;
	for (text = config_string("display.menu_pins"); text && *text && goat_pins.pinned_count < GOAT_PINS; )
	{
		size_t length;

		while (*text == ' ')
			text++;
		length = strcspn(text, " ");
		if (length > 0 && length < GOAT_PIN_LENGTH)
		{
			char *id = goat_pins.pinned[goat_pins.pinned_count];

			memcpy(id, text, length);
			id[length] = 0;
			if (!goat_pins_has(id))
				goat_pins.pinned_count++;
		}
		text += length;
	}
}

/* a pin's row: its page's screen and its row there shown on this machine
(FALSE: none, its page's row not shown, or a profile's with none edited) */
static boolean goat_pin_row(char const *id, struct goat_row *listed)
{
	char page[GOAT_PIN_LENGTH];
	char const *key = strchr(id, ':');

	if (!key || key == id || (size_t)(key - id) >= sizeof(page))
		return FALSE;
	memcpy(page, id, (size_t)(key - id));
	page[key - id] = 0;
	listed->page = goat_model_screen(page);
	listed->row = goat_model_row(listed->page, key + 1);
	listed->heading = NULL;
	return listed->row && listed->row->label;
}

/* PINNED's rows: the pins, held as they were while it is the tab */
static void goat_pins_list(void)
{
	short index;

	goat_pins_read();
	if (goat.tab == GOAT_TAB_PINNED && goat_pins.holding)
		return;
	for (index = 0; index < goat_pins.pinned_count; index++)
		memcpy(goat_pins.held[index], goat_pins.pinned[index], GOAT_PIN_LENGTH);
	goat_pins.held_count = goat_pins.pinned_count;
	goat_pins.holding = goat.tab == GOAT_TAB_PINNED;
}

/* whether PINNED is shown: a row pinned, or its rows held while it is the
tab */
static boolean goat_pins_shown(void)
{
	goat_pins_list();
	return goat_pins.pinned_count > 0 || (goat_pins.holding && goat_pins.held_count > 0);
}

/* a row pinned, or unpinned (written at once); FALSE if it was not written */
static boolean goat_pin_switch(char const *id)
{
	char text[GOAT_PINS * (GOAT_PIN_LENGTH + 1)];
	boolean was;
	short index;

	goat_pins_read();
	was = goat_pins_has(id);
	if (!was && goat_pins.pinned_count >= GOAT_PINS)
		return FALSE;
	text[0] = 0;
	for (index = 0; index < goat_pins.pinned_count; index++)
	{
		if (strcmp(goat_pins.pinned[index], id))
			snprintf(text + strlen(text), sizeof(text) - strlen(text), "%s%s", text[0] ? " " : "",
				goat_pins.pinned[index]);
	}
	if (!was)
		snprintf(text + strlen(text), sizeof(text) - strlen(text), "%s%s", text[0] ? " " : "", id);
	if (!config_write("display.menu_pins", text))
	{
		platform_log("menus: GOAT settings: the pins were not written");
		return FALSE;
	}
	goat_pins_read();
	return TRUE;
}

#include "goat_bind.inc"

/* the tab's rows, read again: its sections' headings (a section none of
whose rows is shown, none) and the rows their pages show */
static void goat_list(void)
{
	struct halo_menu_model const *model = menu_engine_model();
	struct halo_menu_model_screen const *tab;
	char name[32];
	char const *heading = NULL;
	long index;

	goat.count = 0;
	goat_pins_list();
	if (goat.tab == GOAT_TAB_PINNED)
	{
		for (index = 0; index < goat_pins.held_count && goat.count < GOAT_MAXIMUM_ROWS; index++)
		{
			if (goat_pin_row(goat_pins.held[index], &goat.rows[goat.count]))
				goat.count++;
		}
		return;
	}
	snprintf(name, sizeof(name), "goat/%s", goat_tab_ids[PIN(goat.tab, 0, GOAT_TAB_COUNT - 1)]);
	tab = goat_model_screen(name);
	for (index = 0; model && tab && index < tab->row_count && goat.count < GOAT_MAXIMUM_ROWS - 1; index++)
	{
		struct halo_menu_model_row const *row = &model->rows[tab->first_row + index];
		struct halo_menu_model_screen const *page = tab;
		struct halo_menu_model_row const *shown = row;

		if (!row->kind)
			continue;
		if (!strcmp(row->kind, "section"))
		{
			heading = row->title;
			continue;
		}
		if (!strcmp(row->kind, "ref"))
		{
			page = goat_model_screen(row->open);
			shown = goat_model_row(page, row->key);
		}
		else if (!strcmp(row->kind, "bind"))
		{
			/* (a page's actions, each a row, under headings of their own) */
			goat_bind_list(tab, row);
			continue;
		}
		else if (strcmp(row->kind, "link"))
			continue;
		if (!shown || !shown->label)
			continue;
		if (heading)
		{
			memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
			goat.rows[goat.count++].heading = heading;
			heading = NULL;
		}
		memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
		goat.rows[goat.count].page = page;
		goat.rows[goat.count++].row = shown;
	}
}

/* the first row of the tab that is not a heading */
static short goat_first_row(void)
{
	return (short)(goat_row_heading(0) && goat.count > 1 ? 1 : 0);
}

/* a choice row's value's word (UTF-8): the model's, else the value's own
(defined with the notices' help, below) */
static void goat_choice_word(struct goat_row const *listed, struct pc_menu_setting const *setting, short index,
	char *text, unsigned int size);

/* a row's value as the table shows it (UTF-8): a choice's word (the
model's, else the value's own), a slider's number, "›" for a row that opens
a screen, none for another */
static void goat_value_text(struct goat_row const *listed, char *text, unsigned int size)
{
	struct pc_menu_setting *setting;
	struct settings_slider const *slider;
	short index = goat_choice_index(listed, &setting);

	text[0] = 0;
	if (setting)
	{
		if (index == NONE)
		{
			if (!settings_value(listed->row->setting, text, size))
				text[0] = 0;
			return;
		}
		goat_choice_word(listed, setting, index, text, size);
		return;
	}
	if ((slider = goat_slider(listed)) != NULL)
	{
		settings_slider_text(slider, settings_slider_value(slider), text, size);
		return;
	}
	if (goat_row_page(listed))
		snprintf(text, size, "%s", GOAT_OPENS);
}

/* a choice's value (its index) kept as a change, unless it is the
setting's own */
static void goat_choice_take(struct pc_menu_setting const *setting, short next)
{
	char stored[96];

	if (setting_text(setting->setting, stored, sizeof(stored), FALSE) &&
		settings_values_same(stored, setting->values[next]))
	{
		settings_pending_remove(setting->setting);
	}
	else
		settings_pending_set(setting->setting, setting->values[next]);
}

/* a choice row's value a step along (wrap: past the last to the first),
kept as a change unless it is the setting's own; FALSE if it did not move */
static boolean goat_choice_step(struct goat_row const *listed, short step, boolean wrap)
{
	struct pc_menu_setting *setting;
	short index = goat_choice_index(listed, &setting);
	short next;
	boolean custom;

	if (!setting || setting->value_count < 1)
		return FALSE;
	next = (short)(index == NONE ? 0 : index + step);
	if (wrap)
		next = (short)((next + setting->value_count) % setting->value_count);
	next = (short)PIN(next, 0, setting->value_count - 1);
	/* (Quality's CUSTOM is not a value of its own, setting_stash's: passed
	over, and at an end not taken) */
	custom = !strcmp(setting->setting, "display.graphics");
	if (custom && !strcmp(setting->values[next], "custom"))
	{
		next = (short)(next + step);
		next = (short)(wrap ? (next + setting->value_count) % setting->value_count :
			PIN(next, 0, setting->value_count - 1));
	}
	if (next == index || (custom && !strcmp(setting->values[next], "custom")))
		return FALSE;
	goat_choice_take(setting, next);
	return TRUE;
}

/* a slider row's value a step along: to its next stop, else by its step,
stopping at its ends; FALSE if it did not move */
static boolean goat_slider_step(struct goat_row const *listed, short step)
{
	struct settings_slider const *slider = goat_slider(listed);
	double value, next;

	if (!slider)
		return FALSE;
	value = settings_slider_value(slider);
	if (slider->stop_count > 1)
	{
		double place = settings_slider_stop_place(slider, value);
		short at = (short)place;
		short stop = step < 0 ? (short)(place > at ? at : at - 1) : (short)(at + 1);

		next = slider->stops[PIN(stop, 0, slider->stop_count - 1)].value;
	}
	else
		next = PIN(value + step * slider->step, slider->least, slider->most);
	if (next == value)
		return FALSE;
	settings_slider_set(slider, next);
	return TRUE;
}

/* whether a row has a change waiting (its plate's bar, its RESET) */
static boolean goat_row_edited(struct goat_row const *listed)
{
	if (listed && listed->bind_kind != GOAT_BIND_NONE)
		return goat_bind_edited(listed);
	return listed && listed->row->setting && settings_pending_find(listed->row->setting) != NONE;
}

/* whether a tab has a row with a change waiting (its folder's dot): its
rows as goat_list reads them */
static boolean goat_tab_edited(short tab)
{
	struct halo_menu_model const *model = menu_engine_model();
	struct halo_menu_model_screen const *screen;
	char name[32];
	long index;

	if (!settings_pending.count)
		return FALSE;
	if (tab == GOAT_TAB_PINNED)
	{
		struct goat_row pinned;

		goat_pins_read();
		for (index = 0; index < goat_pins.pinned_count; index++)
		{
			if (goat_pin_row(goat_pins.pinned[index], &pinned) && goat_row_edited(&pinned))
				return TRUE;
		}
		return FALSE;
	}
	snprintf(name, sizeof(name), "goat/%s", goat_tab_ids[PIN(tab, 0, GOAT_TAB_COUNT - 1)]);
	screen = goat_model_screen(name);
	for (index = 0; model && screen && index < screen->row_count; index++)
	{
		struct halo_menu_model_row const *row = &model->rows[screen->first_row + index];
		struct halo_menu_model_row const *shown;

		if (goat_bind_row_kind(row) != GOAT_BIND_NONE && goat_bind_kind_pending(goat_bind_row_kind(row)))
			return TRUE;
		if (!row->kind || strcmp(row->kind, "ref"))
			continue;
		shown = goat_model_row(goat_model_screen(row->open), row->key);
		if (shown && shown->setting && settings_pending_find(shown->setting) != NONE)
			return TRUE;
	}
	return FALSE;
}

/* whether a choice is drawn as a bar: GOAT_BAR_LEAST values or more, its
words numbers rising (a word before them or after them all, as OFF or
NATIVE, passed over), not Quality (its CUSTOM is no value of its own) */
static boolean goat_choice_bar(struct goat_row const *listed, struct pc_menu_setting const *setting)
{
	char word[96];
	double last = 0.0;
	short index, numbers = 0;
	boolean trailing = FALSE;

	if (!setting || setting->value_count < GOAT_BAR_LEAST || !strcmp(setting->setting, "display.graphics"))
		return FALSE;
	for (index = 0; index < setting->value_count; index++)
	{
		char *after;
		double number = strtod(setting->values[index], &after);

		goat_choice_word(listed, setting, index, word, sizeof(word));
		if (!setting->values[index][0] || *after || word[0] < '0' || word[0] > '9')
		{
			if (numbers)
				trailing = TRUE;
			continue;
		}
		if (trailing || (numbers && number <= last))
			return FALSE;
		last = number;
		numbers++;
	}
	return numbers >= GOAT_BAR_LEAST - 2;
}

/* a choice's value's place along its bar, in thousandths */
static short goat_choice_thousandths(struct pc_menu_setting const *setting, short index)
{
	if (index == NONE || setting->value_count < 2)
		return 0;
	return (short)((long)index * 1000 / (setting->value_count - 1));
}

/* a choice's default's index among its values, NONE if none is */
static short goat_choice_default(struct pc_menu_setting const *setting)
{
	char fallback[96];
	short index;

	if (!setting_text(setting->setting, fallback, sizeof(fallback), TRUE))
		return NONE;
	for (index = 0; index < setting->value_count; index++)
	{
		if (settings_values_same(setting->values[index], fallback))
			return index;
	}
	return NONE;
}

/* a slider's value's place along its bar, in thousandths */
static short goat_slider_thousandths(struct settings_slider const *slider, double value)
{
	if (slider->stop_count < 2 && slider->most <= slider->least)
		return 0;
	return (short)(PIN(settings_slider_fraction(slider, value), 0.0, 1.0) * 1000.0 + 0.5);
}

/* a value cell's control (kind="control"): a bar for a slider and for a
choice of numbers, filled to its value, notched at its default, its arrow
at an end it is at; none for another (its words alone) */
static void goat_control(struct goat_row const *listed, struct menu_table_cell *cell)
{
	struct pc_menu_setting *setting;
	struct settings_slider const *slider;
	short index = goat_choice_index(listed, &setting);

	if (setting && goat_choice_bar(listed, setting))
	{
		short fallback = goat_choice_default(setting);

		cell->control = MENU_TABLE_CONTROL_BAR;
		cell->control_value = goat_choice_thousandths(setting, index);
		cell->control_limit = (short)(index == 0 ? -1 : index == setting->value_count - 1 ? 1 : 0);
		if (fallback != NONE)
			cell->control_mark = goat_choice_thousandths(setting, fallback);
		return;
	}
	if ((slider = goat_slider(listed)) != NULL)
	{
		double value = settings_slider_value(slider), fallback;
		char text[64];

		cell->control = MENU_TABLE_CONTROL_BAR;
		cell->control_value = goat_slider_thousandths(slider, value);
		cell->control_limit = (short)(value <= slider->least ? -1 : value >= slider->most ? 1 : 0);
		if (setting_text(slider->setting, text, sizeof(text), TRUE) &&
			settings_slider_text_value(slider, text, &fallback))
		{
			cell->control_mark = goat_slider_thousandths(slider, fallback);
		}
	}
}

/* a click or a tap along a row's bar (pick, in thousandths): a choice's
value nearest it, a slider's (its nearest stop, else to its step); FALSE if
it is the value already or the row has no bar */
static boolean goat_pick(struct goat_row const *listed, short pick)
{
	struct pc_menu_setting *setting;
	struct settings_slider const *slider;
	double fraction = PIN(pick, 0, 1000) / 1000.0, value, next;
	short index = goat_choice_index(listed, &setting);

	if (setting && goat_choice_bar(listed, setting))
	{
		short at = (short)(fraction * (setting->value_count - 1) + 0.5);

		if (at == index)
			return FALSE;
		goat_choice_take(setting, at);
		return TRUE;
	}
	if ((slider = goat_slider(listed)) == NULL)
		return FALSE;
	value = settings_slider_value(slider);
	if (slider->stop_count > 1)
		next = slider->stops[(short)(fraction * (slider->stop_count - 1) + 0.5)].value;
	else
		next = PIN(settings_slider_round(slider->least + fraction * (slider->most - slider->least), slider->step),
			slider->least, slider->most);
	if (next == value)
		return FALSE;
	settings_slider_set(slider, next);
	return TRUE;
}

/* ---- the row source goat.rows */

/* a row that is a heading given the focus: the one past it, the way the
focus was going */
static short goat_off_heading(struct menu_table_view *view, short focused, short shown)
{
	short index = (short)(goat.first + focused);

	if (focused == NONE || view->hover || index >= goat.count || !goat_row_heading(index))
		return focused;
	if (goat.chosen > index && index == 0)
	{
		if (view->titles)
		{
			view->focus_titles = TRUE;
			view->focus = NONE;
			return NONE;
		}
		index = 1;
	}
	else
		index = (short)(goat.chosen > index ? index - 1 : index + 1);
	index = (short)PIN(index, 0, goat.count - 1);
	goat.first = (short)PIN(goat.first, index - shown + 1, index);
	focused = (short)(index - goat.first);
	view->focus = focused;
	view->focus_titles = FALSE;
	return focused;
}

static void goat_update(struct menu_table_view *view)
{
	short shown = view->shown;
	short focused = view->focused;

	goat_list();
	goat_bind_frame();
	if (goat.refocus && shown > 0 && goat.count > 0)
	{
		goat.refocus = FALSE;
		goat.first = 0;
		goat.chosen = goat_first_row();
		focused = (short)(goat.chosen - goat.first);
		view->focus = focused;
	}
	/* (a key of the keyboard's, keys="extended", asked for a row past the
	rows on the table: scrolled to, the focus given it) */
	else if (view->want != NONE && view->want >= 0 && view->want < goat.count && shown > 0)
	{
		goat.first = (short)PIN(goat.first, view->want - shown + 1, view->want);
		focused = (short)(view->want - goat.first);
		view->focus = focused;
	}
	if (focused != NONE && focused == shown - 1 && goat.first + shown < goat.count && list_scrolls_at_end())
	{
		goat.first++;
		view->focus = --focused;
	}
	else if (focused == 0 && goat.first > 0 && list_scrolls_at_end())
	{
		goat.first--;
		view->focus = ++focused;
	}
	goat.first = (short)PIN(goat.first, 0, MAX(0, goat.count - shown));
	focused = goat_off_heading(view, focused, shown);
	/* (a heading is never chosen: the pointer resting on one leaves the
	row chosen as it was) */
	if (focused != NONE && focused >= 0 && focused < shown && !goat_row_heading((short)(goat.first + focused)))
		goat.chosen = (short)(goat.first + focused);
	goat.chosen = (short)PIN(goat.chosen, 0, MAX(0, goat.count - 1));
	if (goat_row_heading(goat.chosen) && goat.chosen + 1 < goat.count)
		goat.chosen++;
	view->count = goat.count;
	view->first = goat.first;
	view->chosen = goat.count ? goat.chosen : NONE;
}

static int goat_heading(short index, unsigned short *words, short size)
{
	if (!goat_row_heading(index) || !goat.rows[index].heading)
		return FALSE;
	halo_menus_utf16(goat.rows[index].heading, words, size);
	return TRUE;
}

/* a row's cells: its label (its plate's marks: a change waiting, not
enabled, pinned), its value (its control); both dimmed while its page does not
enable it */
static void goat_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	struct goat_row const *listed = goat_row_at(index);
	char text[96];

	(void)focused;
	cell->frame = NONE;
	if (!listed)
		return;
	if (listed->bind_kind != GOAT_BIND_NONE)
	{
		goat_bind_cell(listed, column, focused, cell);
		return;
	}
	if (!strcmp(column, "label"))
	{
		char id[GOAT_PIN_LENGTH];

		snprintf(text, sizeof(text), "%s", listed->row->label);
		cell->edited = (short)goat_row_edited(listed);
		if (goat_pin_id(listed, id, sizeof(id)))
		{
			goat_pins_read();
			cell->pin = (short)(goat_pins_has(id) ? 2 : 1);
		}
	}
	else if (!strcmp(column, "value"))
	{
		goat_value_text(listed, text, sizeof(text));
		goat_control(listed, cell);
	}
	else
		return;
	halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
	cell->disabled = (short)goat_row_dimmed(listed);
}

/* back from a page a row opened: the profile edited again if the page let
go of it, and each change kept as it opened that the page dropped and did
not write (its setting's own as it was then: a page's OK writes them) put
back, the page's own kept as they are */
static void goat_returned(void)
{
	char stored[96];
	short index;

	if (goat.profile_index != NONE && !player_ui_get_edit_player_profile())
		player_ui_begin_editing_profile(goat.profile_index);
	for (index = 0; index < goat.kept_count; index++)
	{
		struct settings_pending const *entry = &goat.kept[index];

		if (settings_pending_find(entry->name) != NONE)
			continue;
		if (!setting_text(entry->name, stored, sizeof(stored), FALSE) ||
			!settings_values_same(stored, goat.kept_stored[index]))
		{
			continue;
		}
		settings_pending_set(entry->name, entry->value);
	}
	goat.kept_count = 0;
}

/* opened: from Settings, on the first tab's first row (PINNED while a row
is pinned, else DISPLAY); back from a page a
row opened, where it was, with the changes kept */
static void goat_opened(void)
{
	if (goat.away)
	{
		goat.away = FALSE;
		goat_returned();
		return;
	}
	goat_pins.holding = FALSE;
	goat_pins_read();
	goat.tab = (short)(goat_pins.pinned_count > 0 ? GOAT_TAB_PINNED : GOAT_TAB_PINNED + 1);
	goat.refocus = TRUE;
	goat_notice_clear();
	goat_notice_migrated();
	goat_bind_reset();
}

struct menu_table_source const pc_menu_goat_source =
{
	goat_update, goat_heading, goat_cell, goat_opened,
};

#include "goat_keep_revert.inc"

/* ---- the row source goat.changes (screens/goat_changes.xml): the changes
waiting, a row each in settings_pending's order */

/* a change's row: its setting's on the first tab that lists it (FALSE where
none does: a page's own, shown by its setting's name and value) */
static boolean goat_pending_row(short pending, struct goat_row *listed)
{
	struct halo_menu_model const *model = menu_engine_model();
	char name[32];
	short tab;
	long index;

	if (!model || pending < 0 || pending >= settings_pending.count)
		return FALSE;
	for (tab = 0; tab < GOAT_TAB_COUNT; tab++)
	{
		struct halo_menu_model_screen const *screen;

		snprintf(name, sizeof(name), "goat/%s", goat_tab_ids[tab]);
		screen = goat_model_screen(name);
		for (index = 0; screen && index < screen->row_count; index++)
		{
			struct halo_menu_model_row const *row = &model->rows[screen->first_row + index];
			struct halo_menu_model_screen const *page;
			struct halo_menu_model_row const *shown;

			if (!row->kind || strcmp(row->kind, "ref"))
				continue;
			page = goat_model_screen(row->open);
			shown = goat_model_row(page, row->key);
			if (shown && shown->label && shown->setting &&
				!strcmp(shown->setting, settings_pending.entries[pending].name))
			{
				listed->page = page;
				listed->row = shown;
				listed->heading = NULL;
				return TRUE;
			}
		}
	}
	return FALSE;
}

static void goat_changes_update(struct menu_table_view *view)
{
	short count = settings_pending.count;
	short shown = view->shown;
	short focused = view->focused;

	if (focused != NONE && focused == shown - 1 && goat.changes_first + shown < count && list_scrolls_at_end())
	{
		goat.changes_first++;
		view->focus = --focused;
	}
	else if (focused == 0 && goat.changes_first > 0 && list_scrolls_at_end())
	{
		goat.changes_first--;
		view->focus = ++focused;
	}
	goat.changes_first = (short)PIN(goat.changes_first, 0, MAX(0, count - shown));
	if (focused != NONE && focused >= 0 && focused < shown)
		goat.changes_chosen = (short)(goat.changes_first + focused);
	goat.changes_chosen = (short)PIN(goat.changes_chosen, 0, MAX(0, count - 1));
	view->count = count;
	view->first = goat.changes_first;
	view->chosen = count ? goat.changes_chosen : NONE;
}

static int goat_changes_heading(short index, unsigned short *words, short size)
{
	(void)index;
	(void)words;
	(void)size;
	return FALSE;
}

/* a change's cells: its setting's label and its new value, as GOAT
Settings' rows show them (a key or button binding's as CONTROLS' bind rows
show it; else its setting's name and value as kept) */
static void goat_changes_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	struct goat_row listed;
	boolean found;
	char text[96], bind_label[96], bind_value[96];

	(void)focused;
	cell->frame = NONE;
	if (index < 0 || index >= settings_pending.count)
		return;
	if (goat_bind_pending_text(settings_pending.entries[index].name, bind_label, sizeof(bind_label),
		bind_value, sizeof(bind_value)))
	{
		if (!strcmp(column, "label"))
			halo_menus_utf16(bind_label, cell->text, MENU_TABLE_TEXT_LENGTH);
		else if (!strcmp(column, "value"))
			halo_menus_utf16(bind_value, cell->text, MENU_TABLE_TEXT_LENGTH);
		return;
	}
	found = goat_pending_row(index, &listed);
	if (!strcmp(column, "label"))
		snprintf(text, sizeof(text), "%s", found ? listed.row->label : settings_pending.entries[index].name);
	else if (!strcmp(column, "value"))
	{
		text[0] = 0;
		if (found)
			goat_value_text(&listed, text, sizeof(text));
		if (!text[0] || !strcmp(text, GOAT_OPENS))
			snprintf(text, sizeof(text), "%s", settings_pending.entries[index].value);
	}
	else
		return;
	halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
}

/* (the changes' screen opened: the first change chosen) */
static void goat_changes_opened(void)
{
	goat.changes_first = 0;
	goat.changes_chosen = 0;
}

struct menu_table_source const pc_menu_goat_changes_source =
{
	goat_changes_update, goat_changes_heading, goat_changes_cell, goat_changes_opened,
};

/* the changes waiting written, as APPLY writes them (the profile edited
still): TRUE if a display change asks KEEP or REVERT over the screen */
static boolean goat_save(struct widget_instance *settings, struct event_record *event, int *deleted)
{
	*deleted = FALSE;
	/* (a display change: set for this run alone, config.toml's written only
	on KEEP, and the question asked over this screen, KEEP or REVERT; the
	other changes written as ever) */
	if (goat_keep_take())
		goat_keep_hold();
	settings_pending_write(FALSE);
	if (!goat_not_saved_stay())
		ui_play_audio_feedback_sound(SOUND_FORWARD);
	return goat_keep.count && goat_keep_open(settings, event, deleted);
}

/* back from Settings (as Settings' Cancel goes), the profile let go of */
static void goat_leave(struct widget_instance *settings, struct event_record *event, int *deleted)
{
	boolean widget_deleted = FALSE;

	settings_pending_clear();
	player_ui_end_editing_profile();
	menu_tags_back(settings, event, &widget_deleted);
	*deleted = widget_deleted;
}

/* a question over Settings, or over its changes, closed (a pop-up: the
screen under it as it was), and the screen up under it: NULL if none is */
static struct widget_instance *goat_question_close(struct widget_instance *widget, struct event_record *event,
	int *deleted)
{
	short local_player_index = widget->local_player_index;
	boolean widget_deleted = FALSE;

	menu_tags_back(widget, event, &widget_deleted);
	*deleted = widget_deleted;
	return ui_widget_port_active_screen(local_player_index);
}

/* ---- the goat.* bindings and the goat actions */

/* a binding's value, UTF-8 ("goat.<name>": nonzero if it has one): the
tab's id, the tabs with a change waiting (their ids), whether PINNED is
shown, the chosen row's label
and help (its note after it), whether it has a change waiting, whether
changes wait and how many, and the words for a tab with no rows */
int pc_menu_goat_value(char const *name, char *value, unsigned long size)
{
	struct goat_row const *listed = goat_row_at(goat.chosen);

	value[0] = 0;
	if (!strncmp(name, "goat.keep_", 10))
		return goat_keep_value(name, value, size);
	if (goat_notice_value(name, value, size))
		return value[0] != 0;
	if (goat_bind_value(listed, name, value, size))
		return value[0] != 0;
	if (!strcmp(name, "goat.tab"))
		snprintf(value, size, "%s", goat_tab_ids[PIN(goat.tab, 0, GOAT_TAB_COUNT - 1)]);
	else if (!strcmp(name, "goat.tab_edited"))
	{
		short tab;

		for (tab = 0; tab < GOAT_TAB_COUNT; tab++)
		{
			size_t at = strlen(value);

			if (goat_tab_edited(tab) && at + strlen(goat_tab_ids[tab]) + 2 <= size)
				snprintf(value + at, size - at, "%s%s", at ? " " : "", goat_tab_ids[tab]);
		}
	}
	else if (!strcmp(name, "goat.pins"))
	{
		if (goat_pins_shown())
			snprintf(value, size, "1");
	}
	else if (!strcmp(name, "goat.edited"))
	{
		if (goat_row_edited(listed))
			snprintf(value, size, "1");
	}
	else if (!strcmp(name, "goat.title"))
		snprintf(value, size, "%s", listed ? listed->row->label : "");
	else if (!strcmp(name, "goat.help"))
	{
		if (listed && listed->row->help)
			snprintf(value, size, "%s%s%s", listed->row->help, listed->row->note ? "\n\n" : "",
				listed->row->note ? listed->row->note : "");
		goat_help_more(listed, value, size);
		goat_notice_help_first(value, size);
	}
	else if (!strcmp(name, "goat.changed"))
	{
		if (settings_pending.count > 0)
			snprintf(value, size, "1");
	}
	else if (!strcmp(name, "goat.pending"))
	{
		if (settings_pending.count == 1)
			snprintf(value, size, "1 CHANGE");
		else if (settings_pending.count > 1)
			snprintf(value, size, "%d CHANGES", (int)settings_pending.count);
	}
	else if (!strcmp(name, "goat.empty"))
	{
		if (!goat.count)
			snprintf(value, size, "No settings here on this machine.");
	}
	return value[0] != 0;
}

/* an action of GOAT Settings' ("goat <what>"; row: the table's row it is
for, NONE for the chosen one): FALSE if it did nothing */
int pc_menu_goat_action(struct widget_instance *widget, struct event_record *event, char const *name, short row,
	int *deleted)
{
	struct goat_row const *listed;
	boolean widget_deleted = FALSE;
	short index;

	*deleted = FALSE;
	/* (a key or a button being taken, or just taken, takes the actions) */
	if (goat_bind_busy(name))
		return TRUE;
	if (!strcmp(name, "goat keep") || !strcmp(name, "goat keep revert"))
		return goat_keep_action(widget, event, name, deleted);
	if (!strncmp(name, "goat tab ", 9))
	{
		for (index = 0; index < GOAT_TAB_COUNT; index++)
		{
			if (!strcmp(name + 9, goat_tab_ids[index]))
			{
				if (goat.tab != index)
				{
					goat.tab = index;
					goat.refocus = TRUE;
				}
				return TRUE;
			}
		}
		return FALSE;
	}
	if (!strcmp(name, "goat cancel"))
	{
		/* (the B posted as KEEP or REVERT ran out, its pop-up closed already) */
		if (goat_keep_stray_back())
			return TRUE;
		/* (changes waiting: the question first, SAVE, DISCARD or CANCEL) */
		if (settings_pending.count)
		{
			platform_log("menus: GOAT settings: leaving with %d changes: asked", (int)settings_pending.count);
			if (menu_screen_open_named(widget, event, "goat_leave", deleted))
				return TRUE;
			platform_log("menus: GOAT settings: there is no screen screens/goat_leave");
		}
		goat_leave(widget, event, deleted);
		return TRUE;
	}
	if (!strcmp(name, "goat apply"))
	{
		if (!settings_pending.count)
			return FALSE;
		goat_save(widget, event, deleted);
		return TRUE;
	}
	/* (the question as B leaves with changes waiting, screens/goat_leave.xml:
	SAVE saves them as APPLY does, then back from Settings, unless KEEP or
	REVERT is asked over it; DISCARD lets go of them, then back) */
	if (!strcmp(name, "goat leave save") || !strcmp(name, "goat leave discard"))
	{
		struct widget_instance *settings = goat_question_close(widget, event, deleted);
		int settings_deleted = FALSE;

		if (!settings)
			return TRUE;
		goat.away = FALSE;
		goat.kept_count = 0;
		if (!strcmp(name, "goat leave save"))
		{
			platform_log("menus: GOAT settings: leaving, %d changes saved", (int)settings_pending.count);
			if (goat_save(settings, event, &settings_deleted))
				return TRUE;
		}
		else
			platform_log("menus: GOAT settings: leaving, %d changes let go of", (int)settings_pending.count);
		goat_leave(settings, event, &settings_deleted);
		return TRUE;
	}
	/* (the changes waiting, as rows: CHANGES opens them, Settings kept as it
	is, as for a page a row opens) */
	if (!strcmp(name, "goat changes"))
	{
		if (!settings_pending.count)
			return FALSE;
		goat.kept_count = 0;
		goat.profile_index = player_ui_get_edit_profile_index();
		goat.away = TRUE;
		if (!menu_screen_open_named(widget, event, "goat_changes", deleted))
		{
			goat.away = FALSE;
			platform_log("menus: GOAT settings: there is no screen screens/goat_changes");
		}
		return TRUE;
	}
	/* (A on a change: let go of, back to Settings with the last) */
	if (!strcmp(name, "goat changes row"))
	{
		index = (short)(row == NONE ? goat.changes_chosen : goat.changes_first + row);
		if (index < 0 || index >= settings_pending.count)
		{
			ui_play_audio_feedback_sound(SOUND_ERROR);
			return TRUE;
		}
		settings_pending_remove(settings_pending.entries[index].name);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		if (!settings_pending.count)
		{
			menu_tags_back(widget, event, &widget_deleted);
			*deleted = widget_deleted;
		}
		return TRUE;
	}
	/* (REVERT ALL and SAVE ALL: the question first) */
	if (!strcmp(name, "goat changes revert") || !strcmp(name, "goat changes save"))
	{
		char const *asks = !strcmp(name, "goat changes revert") ? "goat_revert_all" : "goat_save_all";

		if (!settings_pending.count)
			return FALSE;
		if (!menu_screen_open_named(widget, event, asks, deleted))
			platform_log("menus: GOAT settings: there is no screen screens/%s", asks);
		return TRUE;
	}
	/* (its OK: every change let go of, or saved as APPLY saves them, then
	back to Settings, KEEP or REVERT asked over it for a display change) */
	if (!strcmp(name, "goat changes revert ok") || !strcmp(name, "goat changes save ok"))
	{
		boolean save = !strcmp(name, "goat changes save ok");
		struct widget_instance *changes = goat_question_close(widget, event, deleted);
		struct widget_instance *settings;
		short local_player_index;
		int settings_deleted = FALSE;

		if (!changes)
			return TRUE;
		platform_log(save ? "menus: GOAT settings: %d changes saved" : "menus: GOAT settings: %d changes reverted",
			(int)settings_pending.count);
		if (!save)
		{
			settings_pending_clear();
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		}
		local_player_index = changes->local_player_index;
		menu_tags_back(changes, event, &widget_deleted);
		settings = ui_widget_port_active_screen(local_player_index);
		if (save && settings)
			goat_save(settings, event, &settings_deleted);
		return TRUE;
	}
	listed = goat_row_at(row != NONE ? row : goat.chosen);
	if (!listed)
		return FALSE;
	if (listed->bind_kind != GOAT_BIND_NONE)
		return goat_bind_action(listed, name);
	if (!strcmp(name, "goat reset"))
	{
		/* (X: the row's change waiting let go of) */
		if (!goat_row_edited(listed))
			return FALSE;
		settings_pending_remove(listed->row->setting);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (!strcmp(name, "goat pin"))
	{
		/* (R3, or a click on the plate's pin mark: the row pinned, or
		unpinned) */
		char id[GOAT_PIN_LENGTH];

		if (!goat_pin_id(listed, id, sizeof(id)))
			return FALSE;
		ui_play_audio_feedback_sound(goat_pin_switch(id) ? SOUND_CURSOR : SOUND_ERROR);
		return TRUE;
	}
	if (!strcmp(name, "goat pick"))
	{
		/* (a click or a tap along the row's bar; elsewhere on it, as A) */
		if (menu_table_control_pick == NONE)
			return pc_menu_goat_action(widget, event, "goat row", row, deleted);
		if (goat_row_dimmed(listed))
			ui_play_audio_feedback_sound(SOUND_ERROR);
		else if (goat_pick(listed, menu_table_control_pick))
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (!strcmp(name, "goat left") || !strcmp(name, "goat right"))
	{
		short step = (short)(!strcmp(name, "goat left") ? -1 : 1);

		if (goat_row_dimmed(listed))
			return FALSE;
		if (goat_choice_step(listed, step, FALSE) || goat_slider_step(listed, step))
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (!strcmp(name, "goat row"))
	{
		char const *page;
		struct pc_menu_setting *setting;

		if (goat_row_dimmed(listed))
		{
			ui_play_audio_feedback_sound(SOUND_ERROR);
			return TRUE;
		}
		goat_choice_index(listed, &setting);
		if (setting)
		{
			if (goat_choice_step(listed, 1, TRUE))
				ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}
		if (goat_slider(listed))
			return TRUE;
		page = goat_row_page(listed);
		if (!page)
		{
			ui_play_audio_feedback_sound(SOUND_ERROR);
			return TRUE;
		}
		memcpy(goat.kept, settings_pending.entries, sizeof(goat.kept));
		goat.kept_count = settings_pending.count;
		for (index = 0; index < goat.kept_count; index++)
		{
			if (!setting_text(goat.kept[index].name, goat.kept_stored[index], sizeof(goat.kept_stored[index]),
				FALSE))
			{
				goat.kept_stored[index][0] = 0;
			}
		}
		goat.profile_index = player_ui_get_edit_profile_index();
		goat.away = TRUE;
		if (!menu_tags_open(widget, event, page, &widget_deleted))
		{
			goat.away = FALSE;
			platform_log("menus: GOAT settings: there is no screen %s", page);
		}
		*deleted = widget_deleted;
		return TRUE;
	}
	return FALSE;
}

/* ---- notices (goat_notice.inc words them). APPLY's settings that could
not be written stay waiting, the band says which, and the help gives the
cause and fix first. The help gives a row's default and whether the player
set it, and a value hand-set in config.toml that the row cannot show. The
first opening after an update says which settings it carried over, and why.
---- */

/* the band's notice, in the place of the changes' count (empty: none),
the changes waiting as it was made, and its words first in the help
(empty: none) */
static char goat_notice[96];
static short goat_notice_changes;
static char goat_notice_help[384];

/* the screen opened: no notice */
static void goat_notice_clear(void)
{
	goat_notice[0] = 0;
	goat_notice_help[0] = 0;
}

/* a notice for the band, the changes waiting now its own */
static void goat_notice_set(char const *text)
{
	snprintf(goat_notice, sizeof(goat_notice), "%s", text);
	goat_notice_help[0] = 0;
	goat_notice_changes = settings_pending.count;
}

/* a setting's row's label, the first of the model's rows that sets it
(NULL: none does) */
static char const *goat_notice_label(char const *setting)
{
	struct halo_menu_model const *model = menu_engine_model();
	long index;

	for (index = 0; model && index < model->row_count; index++)
	{
		struct halo_menu_model_row const *row = &model->rows[index];

		if (row->setting && row->label && !strcmp(row->setting, setting))
			return row->label;
	}
	return NULL;
}

/* after APPLY's writes: the settings not written kept waiting and the band
saying so, the cause and fix first in the help; FALSE: all were written */
static boolean goat_not_saved_stay(void)
{
	short index;

	if (!settings_write_failed.count)
	{
		goat_notice_clear();
		return FALSE;
	}
	for (index = 0; index < settings_write_failed.count; index++)
		settings_pending_set(settings_write_failed.entries[index].name, settings_write_failed.entries[index].value);
	goat_notice_not_saved(settings_write_failed.count, goat_notice_label(settings_write_failed.entries[0].name),
		goat_notice, sizeof(goat_notice));
	goat_notice_changes = settings_pending.count;
	goat_notice_not_saved_help(config_write_error(), goat_notice_help, sizeof(goat_notice_help));
	platform_log("menus: GOAT settings APPLY: %s (%s)", goat_notice, goat_notice_help);
	ui_play_audio_feedback_sound(SOUND_ERROR);
	return TRUE;
}

/* the band's text while there is a notice (TRUE: goat.pending's); a change
made since lets it go, the count back */
static boolean goat_notice_value(char const *name, char *value, unsigned long size)
{
	if (goat_notice[0] && settings_pending.count != goat_notice_changes)
		goat_notice_clear();
	if (strcmp(name, "goat.pending") || !goat_notice[0])
		return FALSE;
	snprintf(value, size, "%s", goat_notice);
	return TRUE;
}

/* the help while a notice stands: its words first */
static void goat_notice_help_first(char *value, unsigned long size)
{
	char row_help[1024];

	if (!goat_notice[0] || !goat_notice_help[0])
		return;
	snprintf(row_help, sizeof(row_help), "%s", value);
	snprintf(value, size, "%s%s%s", goat_notice_help, row_help[0] ? " " : "", row_help);
}

/* the first opening after an update carried settings over from an older
version's config.toml (port_config.c's config_note_migration): the band says
so and the help names each and why, until a change is made; once a run */
static void goat_notice_migrated(void)
{
	static boolean shown;
	int total = config_migrations_total(), index;
	unsigned long used;
	char notice[96];

	if (shown || total <= 0)
		return;
	shown = TRUE;
	snprintf(notice, sizeof(notice), "UPDATE CHANGED %d SETTING%s: SEE HELP", total, total == 1 ? "" : "S");
	goat_notice_set(notice);
	used = (unsigned long)snprintf(goat_notice_help, sizeof(goat_notice_help),
		"This version updated your config.toml:");
	for (index = 0; used < sizeof(goat_notice_help); index++)
	{
		char const *name, *why, *label;
		int written;

		if (!config_migration(index, &name, &why))
			break;
		label = goat_notice_label(name);
		written = snprintf(goat_notice_help + used, sizeof(goat_notice_help) - used, "%s %s: %s",
			index ? ";" : "", label ? label : name, why);
		if (written < 0 || used + (unsigned long)written >= sizeof(goat_notice_help))
		{
			goat_notice_help[used] = 0;
			break;
		}
		used += (unsigned long)written;
	}
	if (index < total && used + 32 < sizeof(goat_notice_help))
		used += (unsigned long)snprintf(goat_notice_help + used, sizeof(goat_notice_help) - used,
			"; and %d more in the log", total - index);
	if (used + 1 < sizeof(goat_notice_help))
		snprintf(goat_notice_help + used, sizeof(goat_notice_help) - used, ".");
	platform_log("menus: GOAT settings opened: %s (%s)", notice, goat_notice_help);
}

/* a line added to the help (after a space) */
static void goat_help_add(char *value, unsigned long size, char const *line)
{
	unsigned long at = strlen(value);

	if (!line[0] || at + 2 >= size)
		return;
	snprintf(value + at, size - at, "%s%s", at ? " " : "", line);
}

/* a choice's value's shown word (UTF-8): the model's, else the value's own */
static void goat_choice_word(struct goat_row const *listed, struct pc_menu_setting const *setting, short index,
	char *text, unsigned int size)
{
	struct halo_menu_model const *model = menu_engine_model();
	long choice;

	snprintf(text, size, "%s", setting->values[index]);
	for (choice = 0; model && choice < listed->row->choice_count; choice++)
	{
		struct halo_menu_model_choice const *shown = &model->choices[listed->row->first_choice + choice];

		if (shown->value && shown->shown && settings_values_same(shown->value, setting->values[index]))
		{
			snprintf(text, size, "%s", shown->shown);
			return;
		}
	}
}

/* the help's lines before the row's own (the panel's lines cut its end): a
value hand-set in config.toml the row cannot show (none while a change
waits), then its default and whether the player set it */
static void goat_help_more(struct goat_row const *listed, char *value, unsigned long size)
{
	struct pc_menu_setting *setting = NULL;
	struct settings_slider const *slider = NULL;
	char const *key;
	char fallback[96], word[96], shown[96], stored[96], line[192], more[400];
	boolean choice, set_by_you;
	double number;
	short index;

	if (!listed || !listed->row || !(key = listed->row->setting))
		return;
	more[0] = 0;
	choice = !strcmp(listed->row->kind, "choice");
	if (!choice && (slider = goat_slider(listed)) == NULL)
		return;
	if (!settings_pending_value(key) && setting_text(key, stored, sizeof(stored), FALSE))
	{
		line[0] = 0;
		if (choice)
			goat_notice_unshown(stored, 0, 0.0, 0.0, goat_choice_index(listed, &setting) != NONE, line, sizeof(line));
		else if (!settings_slider_text_value(slider, stored, &number))
			goat_notice_unshown(stored, 1, slider->typed_least, slider->typed_most, 0, line, sizeof(line));
		/* (a volume's kept as an amplitude, its range a place's: not said) */
		else if (!slider->volume && !settings_slider_valid(slider, number))
			goat_notice_unshown(stored, 1, slider->typed_least, slider->typed_most, 0, line, sizeof(line));
		goat_help_add(more, sizeof(more), line);
	}
	if (!setting_text(key, fallback, sizeof(fallback), TRUE))
		fallback[0] = 0;
	word[0] = 0;
	if (choice)
	{
		goat_choice_index(listed, &setting);
		for (index = 0; setting && index < setting->value_count; index++)
		{
			if (settings_values_same(setting->values[index], fallback))
			{
				goat_choice_word(listed, setting, index, word, sizeof(word));
				break;
			}
		}
	}
	else if (settings_slider_text_value(slider, fallback, &number))
		settings_slider_text(slider, number, word, sizeof(word));
	goat_value_text(listed, shown, sizeof(shown));
	/* (set by you: config.toml has it, or a profile's value is not its default) */
	if (strncmp(key, "profile.", 8) && !config_per_player(key))
		set_by_you = config_is_set(key) != 0;
	else
		set_by_you = setting_text(key, stored, sizeof(stored), FALSE) && !settings_values_same(stored, fallback);
	/* (a value the row cannot show: its line says what was set) */
	goat_notice_default(word, shown, set_by_you && !more[0], line, sizeof(line));
	goat_help_add(more, sizeof(more), line);
	if (more[0])
	{
		goat_help_add(more, sizeof(more), value);
		snprintf(value, size, "%s", more);
	}
}
