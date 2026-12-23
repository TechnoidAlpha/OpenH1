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
opens the changes waiting as rows in a pop-up over it (the row source
goat.changes, screens/goat_changes.xml): A lets go of one, REVERT and SAVE
ask first (screens/goat_revert_all.xml, screens/goat_save_all.xml). */

/* (menu_tags.c's: a screen opened from a widget, and the history's last
gone back to) */
boolean menu_tags_open(struct widget_instance *widget, struct event_record *event, char const *screen,
	boolean *deleted);
void menu_tags_back(struct widget_instance *widget, struct event_record *event, boolean *deleted);

#define GOAT_TAB_COUNT 10
#define GOAT_MAXIMUM_ROWS 224
/* (a choice drawn as a bar: of this many values at least, numbers) */
#define GOAT_BAR_LEAST 5
/* a choice of at least this many values, not drawn as a bar, opens its
values in a list pop-up as A, or a click, chooses its row
(screens/goat_choices.xml); its arrows still step it */
#define GOAT_LIST_LEAST 5
/* (a row that opens a page: its value "›") */
#define GOAT_OPENS "\342\200\272"

/* (the notices: goat_notice.inc words them, the hooks at this file's end) */
#include "goat_notice.inc"
/* (HELP's pages, and where among them it is) */
#include "goat_help.inc"
struct goat_row;
static void goat_notice_clear(void);
static void goat_notice_set(char const *text);
boolean shield_color_named(char const *name, real_rgb_color *color); /* port: port/linux/game/shield_color.c */
static void goat_leave(struct widget_instance *settings, struct event_record *event, int *deleted);
static void goat_notice_migrated(void);
static boolean goat_not_saved_stay(void);
static short goat_restart_pending(void);
static boolean goat_restart_stay(short restart);
static boolean goat_restart_value(char *value, unsigned long size);
static boolean goat_restart_now(void);
static boolean goat_restart_can(void);
static void goat_pending_words(short count, short restart, char *value, unsigned long size);
static boolean goat_notice_value(char const *name, char *value, unsigned long size);
static void goat_notice_help_first(char *value, unsigned long size);
static void goat_help_more(struct goat_row const *listed, boolean on_default, char *value, unsigned long size);
static void goat_help_lit(char *value, unsigned long size);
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
	"pinned", "display", "graphics", "audio", "controls", "gameplay", "access", "system", "vr", "help"
};

/* port: (#1731: VR, pre-PR Settings' VR tab, VR's page: shown only while
the game plays in the headset, halo_menus_platform's "vr" (the tab bar's
if="goat.vr"), its rows that platform's too) */
#define GOAT_TAB_VR (GOAT_TAB_COUNT - 2)

static boolean goat_tab_shown(short tab)
{
	return tab != GOAT_TAB_VR || halo_menus_platform("vr", 2) > 0;
}

/* a row of the table: a section's heading (row NULL), or a page's row and
the page's screen it is read from (a link's own, its tab's screen) */
struct goat_row
{
	struct halo_menu_model_screen const *page;
	struct halo_menu_model_row const *row;
	char const *heading;
	/* (a long group's expand row's, SHOW ALL or SHOW FEWER: its group's
	rows, 0 for another row; whether the group is open, and whether a row it
	hides has a change waiting: goat_expand_list) */
	short expand_count;
	boolean expand_open, expand_edited;
	/* (a bind row's: what it is, GOAT_BIND_NONE for another row, and its
	action, 1 on: goat_bind.inc) */
	short bind_kind, bind;
	/* (a HELP row's: its line of the page shown + 1, 0 for another row) */
	short help;
	/* (a page section's row: the section's place in its tab + 1, 0 for
	another row) */
	short section;
};

static struct
{
	short tab;
	struct goat_row rows[GOAT_MAXIMUM_ROWS];
	short count, first, chosen;
	/* (the tab opened afresh: the focus on its first row; quiet, the first
	row chosen while the focus stays where it is: a search's field typed
	into) */
	boolean refocus, refocus_quiet;
	/* (a page section open, its place in the tab + 1, 0: none; and the
	section's row to choose back from its page) */
	short section, section_jump;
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
	/* (a choice's values' pop-up, screens/goat_choices.xml: the row that
	opened it, its first row and the one chosen, and whether it has just
	opened, its value not yet put in view) */
	struct goat_row choices_row;
	short choices_first, choices_chosen;
	boolean choices_fresh;
	/* port: (the slider the pointer last set, its place in rows + 1, 0:
	none; the wheel steps it while the pointer stays on it, goat_wheel_steps) */
	short engaged;
	/* port: (a slider's number being typed: its row listed + 1, 0: none; in
	the text field, or on a controller's on-screen keyboard (up), its words
	there: goat_type_begin) */
	short typing;
	boolean keyboard_up;
	wchar_t keyboard_text[16];
	/* port: (a click on a slider's bar, taken at once: its row + 1, 0: none,
	and the slider's change before it, so that a double click puts that back
	before its number is typed: goat_undo_click) */
	short undo_row;
	boolean undo_had;
	char undo_value[80];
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

static char const *goat_state_reason(char const *term, unsigned long length, boolean not);

/* whether a model's row's condition (when=) holds but for its terms of
another row's value ("<key>=<value>", "!" or not, as holding) and of the
game's state (goat_state_reason's, as holding): a row only those hide is
shown, dimmed (FRAME RATE LIMIT with VSync on, TOUCH CROUCH off a
touchscreen), a platform's hiding it still */
static boolean goat_model_shown(char const *condition)
{
	if (!condition || !*condition)
		return TRUE;
	while (*condition)
	{
		unsigned long length = (unsigned long)strcspn(condition, " ");
		char const *end = condition + length;
		boolean all = length > 0;

		while (condition < end)
		{
			unsigned long term = (unsigned long)strcspn(condition, "+ ");
			boolean not = *condition == '!';

			if (!memchr(condition, '=', term) && !goat_state_reason(condition + not, term - not, FALSE) &&
				settings_condition_term(NULL, condition + not, term - not) == not)
			{
				all = FALSE;
			}
			condition += term;
			if (*condition == '+')
				condition++;
		}
		if (all)
			return TRUE;
		while (*condition == ' ')
			condition++;
	}
	return FALSE;
}

/* whether a model's row's same-place chain (its rows of same_place=, a
platform's or the game's state's variants of one row: RENDER RESOLUTION's
MetalFX and DLSS ones) has another row that its page shows, or, before it,
one only another row's value or the game's state hides: a chain lists one
row (goat_model_row's second pass) */
static boolean goat_place_taken(struct halo_menu_model_screen const *screen, long index)
{
	struct halo_menu_model_row const *rows = &menu_engine_model()->rows[screen->first_row];
	long first = index, last = index, other;

	while (first > 0 && rows[first].same_place)
		first--;
	while (last + 1 < screen->row_count && rows[last + 1].same_place)
		last++;
	for (other = first; other <= last; other++)
	{
		if (other != index && (goat_model_condition(screen, rows[other].when) ||
			(other < index && goat_model_shown(rows[other].when))))
		{
			return TRUE;
		}
	}
	return FALSE;
}

/* a page's row of the key that its page shows (the first, a platform's or
an add-on's each a row of its own), else the first only another row's
value or the game's state hides (goat_model_shown: listed dimmed,
goat_row_dimmed) where its same-place chain lists no other
(goat_place_taken), NULL if none is (or the page is a profile's and none
is edited) */
static struct halo_menu_model_row const *goat_model_row(struct halo_menu_model_screen const *screen,
	char const *key)
{
	struct halo_menu_model const *model = menu_engine_model();
	long index;
	short pass;

	if (!model || !screen || !key || (screen->profile && !player_ui_get_edit_player_profile()))
		return NULL;
	for (pass = 0; pass < 2; pass++)
	{
		for (index = 0; index < screen->row_count; index++)
		{
			struct halo_menu_model_row const *row = &model->rows[screen->first_row + index];

			if (row->key && !strcmp(row->key, key) &&
				(pass ? goat_model_shown(row->when) && !goat_place_taken(screen, index) :
				goat_model_condition(screen, row->when)))
			{
				return row;
			}
		}
	}
	return NULL;
}

/* a tab's ref row for a page's row that gives it its own label= (help
FALSE) or help= (TRUE), the first tab's that has one, else NULL */
static struct halo_menu_model_row const *goat_ref_giving(struct halo_menu_model_screen const *page,
	struct halo_menu_model_row const *shown, boolean help)
{
	struct halo_menu_model const *model = menu_engine_model();
	char name[32];
	short tab;
	long index;

	if (!model || !page || !shown || !shown->key)
		return NULL;
	for (tab = 0; tab < GOAT_TAB_COUNT; tab++)
	{
		struct halo_menu_model_screen const *screen;

		snprintf(name, sizeof(name), "goat/%s", goat_tab_ids[tab]);
		screen = goat_model_screen(name);
		for (index = 0; screen && index < screen->row_count; index++)
		{
			struct halo_menu_model_row const *row = &model->rows[screen->first_row + index];

			if (row->kind && !strcmp(row->kind, "ref") && (help ? row->help : row->label) && row->open &&
				row->key && !strcmp(row->open, page->name) && !strcmp(row->key, shown->key))
				return row;
		}
	}
	return NULL;
}

/* a page's row's label as GOAT Settings shows it: a tab's own words for it
(its ref row's label=), else the page row's */
static char const *goat_label(struct halo_menu_model_screen const *page,
	struct halo_menu_model_row const *shown)
{
	struct halo_menu_model_row const *ref = goat_ref_giving(page, shown, FALSE);

	return ref ? ref->label : shown ? shown->label : NULL;
}

/* a page's row's help as GOAT Settings shows it: a tab's own (its ref row's
help=), else the page row's */
static char const *goat_help(struct halo_menu_model_screen const *page,
	struct halo_menu_model_row const *shown)
{
	struct halo_menu_model_row const *ref = goat_ref_giving(page, shown, TRUE);

	return ref ? ref->help : shown ? shown->help : NULL;
}

static boolean goat_row_heading(short index)
{
	return index >= 0 && index < goat.count && !goat.rows[index].row && !goat.rows[index].expand_count && !goat.rows[index].help &&
		!goat.rows[index].section;
}

static struct goat_row const *goat_row_at(short index)
{
	return index >= 0 && index < goat.count && goat.rows[index].row ? &goat.rows[index] : NULL;
}

/* HELP, the last tab: its pages (goat_help.inc), TOPICS first; A on a row
with a link opens its page, B goes back a page, on the row that opened it;
another tab, or Settings opening afresh, starts at TOPICS */
#define GOAT_TAB_HELP (GOAT_TAB_COUNT - 1)

static struct goat_help_place goat_help_at;

/* a HELP row's line (NULL: not one) */
static struct goat_help_line const *goat_help_row(short index)
{
	return index >= 0 && index < goat.count && goat.rows[index].help ?
		goat_help_line_of(&goat_help_at, (short)(goat.rows[index].help - 1)) : NULL;
}

/* HELP's rows: the page's title its heading, then its lines */
static void goat_help_list(void)
{
	struct goat_help_page const *page = goat_help_page_of(&goat_help_at);
	short line;

	memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
	goat.rows[goat.count++].heading = page->title;
	for (line = 0; line < page->count && goat.count < GOAT_MAXIMUM_ROWS; line++)
	{
		memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
		goat.rows[goat.count++].help = (short)(line + 1);
	}
}

/* a HELP row's cells: its words, and a link's arrow */
static void goat_help_cell(short index, char const *column, struct menu_table_cell *cell)
{
	struct goat_help_line const *line = goat_help_row(index);

	if (!line)
		return;
	if (!strcmp(column, "label"))
		halo_menus_utf16(line->label, cell->text, MENU_TABLE_TEXT_LENGTH);
	else if (!strcmp(column, "value") && line->link)
	{
		halo_menus_utf16(GOAT_OPENS, cell->text, MENU_TABLE_TEXT_LENGTH);
		cell->opens = MENU_TABLE_OPENS_PAGE;
	}
}

/* the chosen HELP row's panel: its words, and what it is about (TRUE where
they are its own) */
static boolean goat_help_value(char const *name, char *value, unsigned long size)
{
	struct goat_help_line const *line = goat_help_row(goat.chosen);

	if (!line)
		return FALSE;
	if (!strcmp(name, "goat.title"))
		snprintf(value, size, "%s", line->label);
	else if (!strcmp(name, "goat.help"))
		snprintf(value, size, "%s", line->text);
	else
		return FALSE;
	return TRUE;
}

/* ---- a page section (page="true" in the model): its tab lists it as one
row that opens a page, the section's rows under its title; B goes back to
that row. What a section gives as goat_list reads it, the page section open
(its place + 1, 0: none) and the section at (its place + 1, its page:
page="true") */
#define GOAT_SECTION_NONE 0
#define GOAT_SECTION_HEADING 1
#define GOAT_SECTION_LINK 2

static short goat_section_kind(short open, short at, boolean page)
{
	if (open)
		return at == open ? GOAT_SECTION_HEADING : GOAT_SECTION_NONE;
	return page ? GOAT_SECTION_LINK : GOAT_SECTION_HEADING;
}

/* a section as goat_list reads it (at: its place + 1; page: page="true";
inside: inside="true", a section of the page section before it): what it
gives (goat_section_kind's), and the section its rows go under (region, its
place + 1) and whether that one is a page (paged). One inside a page section
keeps that section's: on its page a heading, on the tab nothing; pre-PR
Settings' ADVANCED GRAPHICS sub-page, DETAIL, LIGHTING and MOTION */
static short goat_section_place(short open, short *region, boolean *paged, short at, boolean page, boolean inside)
{
	if (inside && *paged)
		return open && open == *region ? GOAT_SECTION_HEADING : GOAT_SECTION_NONE;
	*region = at;
	*paged = page;
	return goat_section_kind(open, at, page);
}

/* whether a row under the section under (its place + 1, 0: before any;
paged: that section a page) is listed: on a page section's page its rows
alone, else every row but a page section's */
static boolean goat_section_lists(short open, short under, boolean paged)
{
	if (open)
		return under == open;
	return !paged;
}

/* B on a page section's page: closed, its row the one to choose (TRUE:
back) */
static boolean goat_section_back(short *open, short *jump);

/* the first row shown back from a page section's page: the row that
opened it (chosen) in the middle, as pre-PR's sub-page's jump (half the rows
shown above it), not at the foot; not back (FALSE): the fallback */
static short goat_back_first(boolean back, short fallback, short chosen, short shown)
{
	if (!back || shown <= 0)
		return fallback;
	return (short)MAX(0, chosen - shown / 2);
}

static boolean goat_section_back(short *open, short *jump)
{
	if (!*open)
		return FALSE;
	*jump = *open;
	*open = 0;
	return TRUE;
}

/* a page section's page's first heading: the way back, the tab's name after
a back arrow (U+2039), "\xE2\x80\xB9 DISPLAY", as pre-PR's sub-page (not the
section's own title, which its row gave); a click on it goes back as B */
static char goat_section_crumb_text[64];

static void goat_section_crumb(char *text, unsigned long size, char const *tab)
{
	snprintf(text, size, "\xE2\x80\xB9 %s", tab && tab[0] ? tab : "BACK");
}

/* on a page section's page, a row's heading: its own page's section's title
(own) where it is not the one before (last), else none (NULL) */
static char const *goat_section_heading(char const *last, char const *own)
{
	if (!own || !own[0] || (last && !strcmp(last, own)))
		return NULL;
	return own;
}

/* the title of the section a model row is under on its own page (NULL:
none) */
static char const *goat_model_section_title(struct halo_menu_model_screen const *page,
	struct halo_menu_model_row const *shown)
{
	struct halo_menu_model const *model = menu_engine_model();
	char const *title = NULL;
	long index;

	for (index = 0; model && page && index < page->row_count; index++)
	{
		struct halo_menu_model_row const *row = &model->rows[page->first_row + index];

		if (row == shown)
			return title;
		if (row->kind && !strcmp(row->kind, "section"))
			title = row->title;
	}
	return NULL;
}

/* a page section's row's section (NULL: not one) */
static struct halo_menu_model_row const *goat_section_row(short index)
{
	struct halo_menu_model const *model = menu_engine_model();
	struct goat_row const *listed = index >= 0 && index < goat.count ? &goat.rows[index] : NULL;

	if (!model || !listed || !listed->section || !listed->page)
		return NULL;
	return &model->rows[listed->page->first_row + listed->section - 1];
}

/* a page section's row's cells: its title, and a page's arrow */
static void goat_section_cell(short index, char const *column, struct menu_table_cell *cell)
{
	struct halo_menu_model_row const *section = goat_section_row(index);

	if (!section)
		return;
	if (!strcmp(column, "label"))
		halo_menus_utf16(section->title, cell->text, MENU_TABLE_TEXT_LENGTH);
	else if (!strcmp(column, "value"))
	{
		halo_menus_utf16(GOAT_OPENS, cell->text, MENU_TABLE_TEXT_LENGTH);
		cell->opens = MENU_TABLE_OPENS_PAGE;
	}
}

/* a page section's row's help: its section's own (help), else what it opens,
"Opens HDR CALIBRATION." (its title), as pre-PR's submenu link */
static void goat_section_help(char const *help, char const *title, char *value, unsigned long size)
{
	if (help && help[0])
		snprintf(value, size, "%s", help);
	else if (title && title[0])
		snprintf(value, size, "Opens %s.", title);
	else
		value[0] = 0;
}

/* the chosen page section's row's panel: its title and its help (TRUE where
they are its own) */
static boolean goat_section_value(char const *name, char *value, unsigned long size)
{
	struct halo_menu_model_row const *section = goat_section_row(goat.chosen);

	if (!section)
		return FALSE;
	if (!strcmp(name, "goat.title"))
		snprintf(value, size, "%s", section->title ? section->title : "");
	else if (!strcmp(name, "goat.help"))
		goat_section_help(section->help, section->title, value, size);
	else
		return FALSE;
	return TRUE;
}

/* whether a row is dimmed: its page does not enable it (enabled=), or
another row's value or the game's state hides it (when=, goat_model_row's
second pass) */
static boolean goat_row_dimmed(struct goat_row const *listed)
{
	return (listed->row->enabled && !goat_model_condition(listed->page, listed->row->enabled)) ||
		(listed->row->when && !goat_model_condition(listed->page, listed->row->when));
}

/* whether a dimmed row takes the action name with an error sound, so that
it goes no further (pre-PR af62ba7bd: Left, Right, A and a click on its
bar all do; X's RESET and R3's PIN still act on it) */
static boolean goat_dimmed_takes(char const *name)
{
	return !strcmp(name, "goat left") || !strcmp(name, "goat right") || !strcmp(name, "goat row") ||
		!strcmp(name, "goat pick");
}

/* a term of the game's state's reason, a dimmed row's (term: its words,
length long, without its "!"; not: it had one): what it needs, or what it
cannot be with; NULL for a term of none (another row's value, or one with
no reason to give) */
static char const *goat_state_reason(char const *term, unsigned long length, boolean not)
{
	static struct
	{
		char const *term, *with, *without;
	} const terms[] =
	{
		{ "in_game", "Only during a game.", "Main menu only." },
		{ "hdr", "Only on an HDR display, with HDR on in the system.", "Not on an HDR display." },
		{ "vrr_system", "Only while the system's variable refresh is on.",
			"Not while the system's variable refresh is on." },
		{ "weapon_held", "Only with a weapon held, during a game.", "Not with a weapon held." },
		{ "temporal_upscale", "This graphics card or its driver cannot run AMD FSR 4.", "Not with AMD FSR 4." },
		{ "temporal_dlss", "Only with NVIDIA DLSS.", "Not with NVIDIA DLSS." },
		{ "temporal_metalfx", "Only with Apple's MetalFX.", "Not with Apple's MetalFX." },
		{ "soft_effects", "Only with the Vulkan renderer.", "Not with the Vulkan renderer." },
		{ "ray_queries", "Needs a graphics card and driver with ray tracing (Vulkan ray queries).",
			"Not with ray tracing." },
		{ "refresh_rates", "The system sets this display's refresh rate.", "Not where the refresh rate can be set." },
		{ "displays", "Only one display is connected.", "Not with more than one display." },
		{ "gyro", "Needs a controller with a gyro (motion sensor), connected.", "Not with a gyro controller." },
		{ "touch", "Only on a touchscreen.", "Not on a touchscreen." },
		{ "vr", "Only while playing in VR.", "Not while playing in VR." },
		{ "mcc_subtitles", "Only with MCC's subtitles found.", "Not with MCC's subtitles found." },
	};
	unsigned long index;

	for (index = 0; index < sizeof(terms) / sizeof(terms[0]); index++)
	{
		if (strlen(terms[index].term) == length && !strncmp(terms[index].term, term, length))
			return not ? terms[index].without : terms[index].with;
	}
	return NULL;
}

/* a term of another row's value's reason, a dimmed row's (label: that row's;
word: the value the term names, as that row shows it; not: the term had a
"!"), and the way to change it: "Only with VSYNC ON: change VSYNC to use
this.", "Not with COLOR FILTER OFF: change COLOR FILTER to use this." (true
and false, where the row shows no word for them: ON and OFF) */
static void goat_value_reason(char const *label, char const *word, boolean not, char *text, unsigned long size)
{
	char const *shown = !strcmp(word, "true") ? "ON" : !strcmp(word, "false") ? "OFF" : word;

	snprintf(text, size, "%s %s %s: change %s to use this.", not ? "Not with" : "Only with", label, shown, label);
}

/* a failing term of another row's value's reason (term: "key=value", its
"!" left off; key_length: its key's): that row's label and the value's
word, as the row shows it (goat_value_reason); FALSE where the page shows
no such row */
static boolean goat_value_term_reason(struct halo_menu_model_screen const *page, char const *term,
	unsigned long key_length, boolean not, char *text, unsigned long size)
{
	struct halo_menu_model const *model = menu_engine_model();
	struct halo_menu_model_row const *row;
	char key[64], word[64];
	long choice;

	if (!model || key_length >= sizeof(key))
		return FALSE;
	snprintf(key, sizeof(key), "%.*s", (int)key_length, term);
	row = goat_model_row(page, key);
	if (!row || !row->label)
		return FALSE;
	snprintf(word, sizeof(word), "%s", term + key_length + 1);
	for (choice = 0; choice < row->choice_count; choice++)
	{
		struct halo_menu_model_choice const *shown = &model->choices[row->first_choice + choice];

		if (shown->value && shown->shown && settings_values_same(shown->value, word))
		{
			snprintf(word, sizeof(word), "%s", shown->shown);
			break;
		}
	}
	/* (that row as GOAT Settings names it: DISPLAY MODE, not its page's
	WINDOW) */
	goat_value_reason(goat_label(page, row), word, not, text, size);
	return TRUE;
}

/* a dimmed row's reason: the first of its enabled= terms that fails (else,
where they hold, its when='s), of the game's state (goat_state_reason) or
of another row's value on its page (goat_value_term_reason), "" if none
does */
static void goat_dimmed_reason(struct goat_row const *listed, char *text, unsigned long size)
{
	char const *condition = listed->row->enabled && !goat_model_condition(listed->page, listed->row->enabled) ?
		listed->row->enabled : listed->row->when;

	text[0] = 0;
	while (condition && *condition)
	{
		unsigned long term = (unsigned long)strcspn(condition, "+ ");
		boolean not = *condition == '!';
		char const *equals = memchr(condition, '=', term);
		char const *reason = equals ? NULL : goat_state_reason(condition + not, term - not, not);
		char one[96];

		if ((reason || equals) && term < sizeof(one))
		{
			memcpy(one, condition, term);
			one[term] = 0;
			if (!goat_model_condition(listed->page, one))
			{
				if (reason)
				{
					snprintf(text, size, "%s", reason);
					return;
				}
				if (goat_value_term_reason(listed->page, one + not, (unsigned long)(equals - condition) - not, not,
					text, size))
					return;
			}
		}
		condition += term;
		while (*condition == '+' || *condition == ' ')
			condition++;
	}
}

/* a dimmed row's help: its reason first (a long help is cut short at the
panel's foot, and the reason is what the player needs) */
static void goat_help_reason_first(struct goat_row const *listed, char *value, unsigned long size)
{
	char reason[160], rest[1024];

	if (!listed || !goat_row_dimmed(listed))
		return;
	goat_dimmed_reason(listed, reason, sizeof(reason));
	if (!reason[0])
		return;
	snprintf(rest, sizeof(rest), "%s", value);
	snprintf(value, size, "%s%s%s", reason, rest[0] ? " " : "", rest);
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

/* ---------- the search (screens/goat_settings.xml's <search value="goat.search">)

What is typed in the band's field (a controller's on the on-screen keyboard,
a touchscreen's at the top's right) finds rows across every tab but PINNED
and HELP, each ranked by menu_search.c's score, as Settings' own search
ranks them (a ref row's GOAT words for it too): the table lists them under
headings of their tab's and section's names, the tab with the best match
first, then its section with the best match, the best match first under
each, each row the tab's own (its changes, its page, its
pin as there). A tab chosen, or B, clears it. */
#define GOAT_SEARCH_LENGTH 31

static struct
{
	char typed[GOAT_SEARCH_LENGTH + 1];
} goat_search;

/* a row found: its tab, its section in the tab (its place there), its
score, and its place among those found in the tabs' order (its index in the
list read) */
struct goat_found
{
	short tab, section;
	long score;
	short order;
};

/* the best score of the rows found of a tab (section NONE) or of a
section of it */
static long goat_found_best(struct goat_found const *found, short count, short tab, short section)
{
	long best = 0;
	short index;

	for (index = 0; index < count; index++)
	{
		if (found[index].tab == tab && (section == NONE || found[index].section == section) &&
			found[index].score > best)
			best = found[index].score;
	}
	return best;
}

/* the rows found in the order the table lists them: by tab, the tab with
the best score first (equal: the tabs' order); in a tab by section, the
section with the best score first (equal: the tab's order); in a section the
best score first (equal: the order read) */
static void goat_search_order(struct goat_found *found, short count)
{
	static long tab_best[GOAT_MAXIMUM_ROWS], section_best[GOAT_MAXIMUM_ROWS];
	short index, at;

	for (index = 0; index < count && index < GOAT_MAXIMUM_ROWS; index++)
	{
		tab_best[found[index].order] = goat_found_best(found, count, found[index].tab, NONE);
		section_best[found[index].order] = goat_found_best(found, count, found[index].tab, found[index].section);
	}
	for (index = 1; index < count; index++)
	{
		struct goat_found entry = found[index];

		for (at = index; at > 0; at--)
		{
			struct goat_found const *before = &found[at - 1];
			boolean after;

			if (tab_best[before->order] != tab_best[entry.order])
				after = tab_best[before->order] > tab_best[entry.order];
			else if (before->tab != entry.tab)
				after = before->tab < entry.tab;
			else if (section_best[before->order] != section_best[entry.order])
				after = section_best[before->order] > section_best[entry.order];
			else if (before->section != entry.section)
				after = before->section < entry.section;
			else if (before->score != entry.score)
				after = before->score > entry.score;
			else
				after = before->order < entry.order;
			if (after)
				break;
			found[at] = found[at - 1];
		}
		found[at] = entry;
	}
}

/* the table's rows for what is typed: each tab's rows that match it (its
refs' and links' a page shows, each once), under headings of their tab's
and their section's names ("CONTROLS › MOUSE") */
static void goat_search_list(void)
{
	struct halo_menu_model const *model = menu_engine_model();
	static struct goat_row rows[GOAT_MAXIMUM_ROWS];
	static struct goat_found found[GOAT_MAXIMUM_ROWS];
	static char const *sections[GOAT_MAXIMUM_ROWS];
	static char headings[GOAT_MAXIMUM_ROWS][64];
	char const *tab_names[GOAT_TAB_COUNT] = { NULL };
	short count = 0, tab, index, last_tab = NONE, last_section = NONE, made = 0;
	char name[32];

	goat.count = 0;
	for (tab = 0; model && tab < GOAT_TAB_COUNT; tab++)
	{
		struct halo_menu_model_screen const *screen;
		char const *section_title = NULL;
		short section = 0;
		long row_index;

		if (tab == GOAT_TAB_PINNED || tab == GOAT_TAB_HELP || !goat_tab_shown(tab))
			continue;
		snprintf(name, sizeof(name), "goat/%s", goat_tab_ids[tab]);
		if (!(screen = goat_model_screen(name)))
			continue;
		tab_names[tab] = screen->tab ? screen->tab : goat_tab_ids[tab];
		for (row_index = 0; row_index < screen->row_count && count < GOAT_MAXIMUM_ROWS / 2; row_index++)
		{
			struct halo_menu_model_row const *row = &model->rows[screen->first_row + row_index];
			struct halo_menu_model_screen const *page = screen;
			struct halo_menu_model_row const *shown = row;
			long score;
			short other;

			if (!row->kind)
				continue;
			if (!strcmp(row->kind, "section"))
			{
				section = (short)(row_index + 1);
				section_title = row->title;
				continue;
			}
			if (!strcmp(row->kind, "ref"))
			{
				page = goat_model_screen(row->open);
				shown = goat_model_row(page, row->key);
			}
			else if (strcmp(row->kind, "link"))
				continue;
			if (!shown || !shown->label)
				continue;
			for (other = 0; other < count && rows[other].row != shown; other++)
				;
			if (other < count)
				continue;
			score = menu_search_score(shown, goat_search.typed);
			if (row != shown && row->label)
				score = MAX(score, menu_search_score(row, goat_search.typed));
			if (!score)
				continue;
			memset(&rows[count], 0, sizeof(rows[count]));
			rows[count].page = page;
			rows[count].row = shown;
			sections[count] = section_title;
			found[count].tab = tab;
			found[count].section = section;
			found[count].score = score;
			found[count].order = count;
			count++;
		}
	}
	goat_search_order(found, count);
	for (index = 0; index < count && goat.count < GOAT_MAXIMUM_ROWS - 1; index++)
	{
		struct goat_found const *each = &found[index];

		if (each->tab != last_tab || each->section != last_section)
		{
			char const *section = sections[each->order];

			last_tab = each->tab;
			last_section = each->section;
			if (section && section[0])
				snprintf(headings[made], sizeof(headings[made]), "%s \342\200\272 %s", tab_names[last_tab], section);
			else
				snprintf(headings[made], sizeof(headings[made]), "%s", tab_names[last_tab]);
			memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
			goat.rows[goat.count++].heading = headings[made++];
		}
		goat.rows[goat.count++] = rows[each->order];
	}
}

/* what is typed (the field's, each letter as it is typed): the rows found
listed from the first */
void pc_menu_goat_search_set(char const *text)
{
	char was[GOAT_SEARCH_LENGTH + 1];

	snprintf(was, sizeof(was), "%s", goat_search.typed);
	snprintf(goat_search.typed, sizeof(goat_search.typed), "%s", text ? text : "");
	if (strcmp(was, goat_search.typed))
	{
		goat.refocus = goat.refocus_quiet = TRUE;
		goat.section = goat.section_jump = 0;
	}
}

static boolean goat_searching(void)
{
	return goat_search.typed[0] != 0;
}

/* the tab's rows, read again: its sections' headings (a section none of
whose rows is shown, none) and the rows their pages show */
static void goat_expand_list(void);

static void goat_list(void)
{
	struct halo_menu_model const *model = menu_engine_model();
	struct halo_menu_model_screen const *tab;
	char name[32];
	char const *heading = NULL;
	long index;
	/* (the section the row read is under, its place + 1, and whether it is
	a page) */
	short under = 0;
	boolean paged = FALSE;
	/* (on a page section's page, a section inside it read: its own page's
	sections not given) */
	boolean grouped = FALSE;
	/* (on a page section's page, the heading of its own page's section last
	given) */
	char const *own_heading = NULL;

	goat.count = 0;
	goat_pins_list();
	if (goat_searching())
	{
		goat_search_list();
		return;
	}
	if (goat.tab == GOAT_TAB_HELP)
	{
		goat_help_list();
		return;
	}
	if (goat.tab == GOAT_TAB_PINNED)
	{
		for (index = 0; index < goat_pins.held_count && goat.count < GOAT_MAXIMUM_ROWS; index++)
		{
			if (goat_pin_row(goat_pins.held[index], &goat.rows[goat.count]))
				goat.count++;
		}
		goat_expand_list();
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
			short at = (short)(index + 1);
			boolean inner = row->inside != 0 && paged;
			short kind = goat_section_place(goat.section, &under, &paged, at, row->page != 0, row->inside != 0);

			/* (a section inside the page section before it: on that page a
			heading, the way back listed before the first; on the tab none) */
			if (inner)
			{
				if (kind == GOAT_SECTION_HEADING && goat.count < GOAT_MAXIMUM_ROWS - 2)
				{
					if (heading == goat_section_crumb_text)
					{
						memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
						goat.rows[goat.count++].heading = heading;
					}
					heading = row->title;
					grouped = TRUE;
				}
				continue;
			}
			heading = kind == GOAT_SECTION_HEADING ? row->title : NULL;
			/* (its page: the way back first, the tab's name) */
			if (goat.section && kind == GOAT_SECTION_HEADING)
			{
				goat_section_crumb(goat_section_crumb_text, sizeof(goat_section_crumb_text), tab->tab);
				heading = goat_section_crumb_text;
			}
			/* (a page section: one row, opening its page) */
			if (kind == GOAT_SECTION_LINK && row->title)
			{
				memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
				goat.rows[goat.count].page = tab;
				goat.rows[goat.count++].section = at;
			}
			continue;
		}
		if (!goat_section_lists(goat.section, under, paged))
			continue;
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
		/* (on a page section's page, its rows under their own page's
		sections, as pre-PR's sub-page: HDR) */
		if (goat.section && !grouped && goat.count < GOAT_MAXIMUM_ROWS - 2)
		{
			char const *own = goat_section_heading(own_heading, goat_model_section_title(page, shown));

			if (own)
			{
				memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
				goat.rows[goat.count++].heading = own;
				own_heading = own;
			}
		}
		memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
		goat.rows[goat.count].page = page;
		goat.rows[goat.count++].row = shown;
	}
	/* (its long groups shut or open: goat_expand_list) */
	goat_expand_list();
}

/* the first row of the tab that is not a heading; back a HELP page, the
row that opened the page left */
static short goat_first_row(void)
{
	short index;

	for (index = 0; goat_help_at.jump && index < goat.count; index++)
	{
		if (goat.rows[index].help == goat_help_at.jump)
		{
			goat_help_at.jump = 0;
			return index;
		}
	}
	goat_help_at.jump = 0;
	/* (back from a page section: its row) */
	for (index = 0; goat.section_jump && index < goat.count; index++)
	{
		if (goat.rows[index].section == goat.section_jump)
		{
			goat.section_jump = 0;
			return index;
		}
	}
	goat.section_jump = 0;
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
	boolean keep_explicit_aa = FALSE;

	/* If the user explicitly switches Temporal AA back to its stored value
	while Path Tracing is being turned on in the same Apply, keep it in
	settings_pending so Pass 1 overrides Pass 0's auto-enabling of DLSS/FSR. */
	if (!strcmp(setting->setting, "display.temporal_aa"))
	{
		char const *pending_pt = settings_pending_value("display.ray_traced_lighting");

		if (pending_pt && !strcmp(pending_pt, "true"))
			keep_explicit_aa = TRUE;
	}

	if (!keep_explicit_aa && setting_text(setting->setting, stored, sizeof(stored), FALSE) &&
		settings_values_same(stored, setting->values[next]))
	{
		settings_pending_remove(setting->setting);
	}
	else
		settings_pending_set(setting->setting, setting->values[next]);

	/* Match visual_setup.c: turning Path Tracing ON in Settings > Graphics
	auto-enables DLSS (NVIDIA) or FSR (AMD/Intel) when Temporal AA is off,
	so the user immediately sees it update and avoids raw 1-SPP PT noise. */
	if (!strcmp(setting->setting, "display.ray_traced_lighting") &&
		!strcmp(setting->values[next], "true"))
	{
		char aa[64] = "";
		char const *best_aa = pt_default_temporal_aa();

		if (best_aa && (!settings_value("display.temporal_aa", aa, sizeof(aa)) || !aa[0] || !strcmp(aa, "off")))
		{
			settings_pending_set("display.temporal_aa", best_aa);
			if (settings_pending_find("display.render_scale") == NONE)
				settings_pending_set("display.render_scale", "0");
		}
	}
}

/* whether a choice row of count values wraps past either end to the
other (A, Left, Right and its arrows): every choice of two values or more
spins round, its arrows never dimmed; a choice drawn as a bar
(goat_choice_bar) stops at its ends, as a slider does */
static boolean goat_choice_wraps(short count, boolean bar)
{
	return count > 1 && !bar;
}

/* the end of a choice or a bar of count values index is at, its arrow that
way dimmed: -1 its first, 1 its last, 0 neither (or no value) */
static short goat_choice_limit(short index, short count)
{
	if (index < 0 || index >= count)
		return 0;
	return (short)(index == 0 ? -1 : index == count - 1 ? 1 : 0);
}

/* whether a choice's value can be chosen, in its pop-up or along its bar
(Quality's CUSTOM is not a value of its own, as goat_choice_step passes it
over: pre-PR af62ba7bd's goat_pick) */
static boolean goat_choices_takes(struct pc_menu_setting const *setting, short index)
{
	return setting && index >= 0 && index < setting->value_count &&
		!(!strcmp(setting->setting, "display.graphics") && !strcmp(setting->values[index], "custom"));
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

/* port: the controller's X held: a slider steps ten at a time, and X's
RESET waits for its release, taken then only if no step was (pre-PR
af62ba7bd) */
static struct
{
	boolean reset_waiting, stepped;
	short reset_row;
	/* (the row's setting: a row of another tab, or of the list rebuilt, at
	that place takes no RESET) */
	char reset_setting[96];
} goat_hold;

static boolean goat_x_held(void)
{
	short gamepad;

	for (gamepad = 0; gamepad < MAXIMUM_GAMEPADS; gamepad++)
	{
		struct gamepad_state const *state = input_get_gamepad_state(gamepad);

		if (state && state->buttons[FIRST_GAMEPAD_ANALOG_BUTTON + _gamepad_analog_button_x] > 0)
			return TRUE;
	}
	return FALSE;
}

/* a slider step's scale (menu_readout_step): ten steps with Shift or the
controller's X held (coarse), a tenth with Ctrl (fine), else one */
static int goat_step_scale_of(boolean coarse, boolean fine)
{
	return coarse ? MENU_READOUT_COARSE : fine ? MENU_READOUT_FINE : MENU_READOUT_NORMAL;
}

static int goat_step_scale(void)
{
	boolean x = goat_x_held();

	if (x)
		goat_hold.stepped = TRUE;
	return goat_step_scale_of(x || input_key_is_down(_key_left_shift) || input_key_is_down(_key_right_shift),
		input_key_is_down(_key_left_control) || input_key_is_down(_key_right_control));
}

/* a slider row's value a step along: to its next stop, else by its step
at goat_step_scale's scale, stopping at its ends; FALSE if it did not move */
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
		next = menu_readout_step(value, slider->step, slider->least, slider->most, step, goat_step_scale(),
			slider->whole);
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

/* the choices that open their values in the pop-up from two values on, as
a list to pick from (the display's and the devices' the game fills in, and
others), by their rows' keys */
static char const goat_choices_dropdowns[] =
	"monitor resolution window_size refresh_rate render_resolution render_resolution_metalfx "
	"render_resolution_dlss resolution_scale shadow_resolution benchmark_map output_device input_device "
	"look_sensitivity invert_look flight_inversion autocenter button_preset joystick_preset subtitles_language";

/* whether a row's key is one of goat_choices_dropdowns */
static int goat_choices_dropdown(char const *key)
{
	char const *word = goat_choices_dropdowns;
	unsigned long length = key ? (unsigned long)strlen(key) : 0;

	while (length && *word)
	{
		unsigned long size = (unsigned long)strcspn(word, " ");

		if (size == length && !strncmp(word, key, length))
			return 1;
		word += size;
		while (*word == ' ')
			word++;
	}
	return 0;
}

/* whether a choice of count values, drawn as a bar or not, a dropdown's or
not, opens them in the pop-up: two or more for a dropdown's, else
GOAT_LIST_LEAST or more, never a bar */
static int goat_choices_lists(int count, int bar, int dropdown)
{
	return count >= (dropdown ? 2 : GOAT_LIST_LEAST) && !bar;
}

/* the pop-up's first row as it opens, the value chosen in the middle of
the shown rows, no row past either end */
static short goat_choices_first(short chosen, short shown, short count)
{
	short first = (short)(chosen - shown / 2);

	if (first > count - shown)
		first = (short)(count - shown);
	return (short)(first < 0 ? 0 : first);
}

/* whether a choice row opens its values in the pop-up */
static boolean goat_choice_listed(struct goat_row const *listed)
{
	struct pc_menu_setting *setting;

	goat_choice_index(listed, &setting);
	return setting && goat_choices_lists(setting->value_count, goat_choice_bar(listed, setting),
		goat_choices_dropdown(listed->row->key));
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
		cell->control_limit = goat_choice_limit(index, setting->value_count);
		if (fallback != NONE)
			cell->control_mark = goat_choice_thousandths(setting, fallback);
		return;
	}
	/* (another choice: its words between its arrows, an arrow dimmed at
	an end only where the choice does not wrap, goat_choice_wraps) */
	if (setting && !goat_slider(listed))
	{
		cell->control_limit = goat_choice_wraps(setting->value_count, FALSE) ? 0 :
			goat_choice_limit(index, setting->value_count);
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

		if (at == index || !goat_choices_takes(setting, at))
			return FALSE;
		goat_choice_take(setting, at);
		return TRUE;
	}
	if ((slider = goat_slider(listed)) == NULL)
		return FALSE;
	if (listed >= goat.rows && listed < goat.rows + goat.count)
		goat.engaged = (short)(listed - goat.rows + 1);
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

/* a slider's bar, or a choice's of numbers, pressed and moved along (the
table's drag): its value where the pointer is along it, at once (a click
kept to undo no longer one, goat.undo_row) */
static void goat_drag(short index, short pick)
{
	struct goat_row const *listed = goat_row_at(index);

	if (!listed || goat.typing || goat_row_dimmed(listed))
		return;
	goat.undo_row = 0;
	if (goat_pick(listed, pick))
		ui_play_audio_feedback_sound(SOUND_CURSOR);
}

/* whether a click on a row's bar (pick: menu_table_control_pick) types a
slider's number: a double click (MENU_TABLE_CONTROL_TYPED), or Ctrl and a
click on it (fine), as pre-PR af62ba7bd's */
static boolean goat_click_types(boolean slider, short pick, boolean fine)
{
	return slider && (pick == MENU_TABLE_CONTROL_TYPED || (pick != NONE && fine));
}

/* what an action does while a slider's number is typed in its field: B
lets go of the number (GOAT_TYPING_BACK); a tab's lets go of it, then goes
on (GOAT_TYPING_DROP); APPLY keeps it, then goes on (GOAT_TYPING_KEEP); A
or a click is the row's (GOAT_TYPING_ROW); anything else waits
(GOAT_TYPING_WAIT) */
enum
{
	GOAT_TYPING_WAIT,
	GOAT_TYPING_BACK,
	GOAT_TYPING_DROP,
	GOAT_TYPING_KEEP,
	GOAT_TYPING_ROW
};

static short goat_typing_gate(char const *name)
{
	if (!strcmp(name, "goat cancel"))
		return GOAT_TYPING_BACK;
	if (!strncmp(name, "goat tab ", 9))
		return GOAT_TYPING_DROP;
	if (!strcmp(name, "goat apply") || !strcmp(name, "goat ok"))
		return GOAT_TYPING_KEEP;
	if (!strcmp(name, "goat row") || !strcmp(name, "goat pick"))
		return GOAT_TYPING_ROW;
	return GOAT_TYPING_WAIT;
}

/* whether a slider's number is being typed in its field (not on the
on-screen keyboard) */
static boolean goat_field_typing(void)
{
	return goat.typing && !goat.keyboard_up && text_field_editing(NULL);
}

/* the number typed for the slider being typed (the text field's, the
on-screen keyboard's): its value, as Settings' field takes it
(settings_slider_typed) */
static void goat_typed(char const *text)
{
	struct goat_row const *listed = goat_row_at((short)(goat.typing - 1));

	goat.typing = 0;
	if (!listed || !(settings_slider.typed = goat_slider(listed)))
		return;
	settings_slider_typed(text);
}

/* a slider's number typed (A on it, a double click or Ctrl and a click on
its bar): with a controller's prompts on the on-screen keyboard, else (the
keyboard's, a touchscreen's own) in the row's field, its number chosen; A
again (Enter) keeps it, B lets go of it, the focus moved keeps it */
static void goat_type_begin(struct widget_instance *widget, struct goat_row const *listed)
{
	struct settings_slider const *slider = goat_slider(listed);
	char text[32];
	short index;

	if (!slider)
		return;
	if (text_field_editing(NULL))
		text_field_end(TRUE);
	settings_slider_field_text(slider, settings_slider_value(slider), text, sizeof(text));
	goat.typing = (short)(listed - goat.rows + 1);
	if (!halo_keyboard_prompts() && !ui_widget_port_touch_menus() && !keyboard_active())
	{
		for (index = 0; text[index] && index < (short)NUMBEROF(goat.keyboard_text) - 1; index++)
			goat.keyboard_text[index] = (wchar_t)(unsigned char)text[index];
		goat.keyboard_text[index] = 0;
		goat.keyboard_up = keyboard_field_launch(goat.keyboard_text, (word)sizeof(goat.keyboard_text), L"VALUE",
			L"The number for the setting");
		if (goat.keyboard_up)
			return;
	}
	text_field_begin_value(widget, text, 7, goat_typed);
}

/* each frame: the number typed kept as the focus moves off its row, or as
the on-screen keyboard closes (unless cancelled) */
static void goat_type_frame(void)
{
	char text[32];
	short index;

	if (!goat.typing)
		return;
	if (!goat.keyboard_up)
	{
		if (!text_field_editing(NULL))
			goat.typing = 0;
		else if (goat.chosen != goat.typing - 1)
			text_field_end(TRUE);
		return;
	}
	if (keyboard_active())
		return;
	goat.keyboard_up = FALSE;
	if (!keyboard_last_kept())
	{
		goat.typing = 0;
		return;
	}
	for (index = 0; goat.keyboard_text[index] && index < (short)sizeof(text) - 1; index++)
		text[index] = (char)goat.keyboard_text[index];
	text[index] = 0;
	goat_typed(text);
}

/* a slider's click kept to undo (goat.undo_row): its change before */
static void goat_undo_keep(struct goat_row const *listed)
{
	char const *value = settings_pending_value(listed->row->setting);

	goat.undo_row = (short)(listed - goat.rows + 1);
	goat.undo_had = value != NULL;
	snprintf(goat.undo_value, sizeof(goat.undo_value), "%s", value ? value : "");
}

/* a double click's first click on a slider undone (its change before put
back), as the second types its number */
static void goat_undo_click(struct goat_row const *listed)
{
	if (goat.undo_row != (short)(listed - goat.rows + 1))
		return;
	goat.undo_row = 0;
	if (goat.undo_had)
		settings_pending_set(listed->row->setting, goat.undo_value);
	else
		settings_pending_remove(listed->row->setting);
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

/* (a table of scroll="pixel"'s: its rows eased to where the d-pad's step,
the wheel or the thumb put them, never moved by the focus but to reveal it;
the row chosen the one under the pointer while the pointer moved last, else
the d-pad's; the engine's focus as it was last put on a row, the first
row's index plus its place on the table, NONE none yet) */
/* ---- long groups (pre-PR Settings', R583): a group of more than
GOAT_EXPAND_MOST rows (a heading's rows to the next heading; PINNED's all)
shows its first GOAT_EXPAND_SHOWN and an expand row, SHOW ALL (N), that A
opens to every row, the row then at its end SHOW FEWER. The groups open are
kept while Settings is open, by tab, page section and heading */
#define GOAT_EXPAND_MOST 12
#define GOAT_EXPAND_SHOWN 8
#define GOAT_EXPAND_GROUPS 16

static struct
{
	struct
	{
		short tab, page;
		char const *heading;
	} open[GOAT_EXPAND_GROUPS];
	short count;
} goat_expand;

/* the rows a group of rows shows: all of a short one, or of one open; a
long one's first GOAT_EXPAND_SHOWN */
static short goat_expand_shown(short rows, boolean open)
{
	return (short)(rows <= GOAT_EXPAND_MOST || open ? rows : GOAT_EXPAND_SHOWN);
}

/* an expand row's words: SHOW FEWER while its group is open, else SHOW ALL
and the group's rows */
static void goat_expand_words(short rows, boolean open, char *text, unsigned long size)
{
	if (open)
		snprintf(text, size, "SHOW FEWER");
	else
		snprintf(text, size, "SHOW ALL (%d)", (int)rows);
}

/* (a row read that starts a group: a heading) */
static boolean goat_expand_heading(struct goat_row const *row)
{
	return !row->row && !row->help && !row->section;
}

/* (the page section open, 0 on a tab's own page) */
static short goat_expand_page(void)
{
	return (short)(goat.section);
}

/* (a group's slot among those open, by its tab, page and heading; NONE where
it is not open and add is FALSE) */
static short goat_expand_slot(short page, char const *heading, boolean add)
{
	short index;

	for (index = 0; index < goat_expand.count; index++)
	{
		if (goat_expand.open[index].tab == goat.tab && goat_expand.open[index].page == page &&
			(heading ? goat_expand.open[index].heading && !strcmp(goat_expand.open[index].heading, heading) :
			!goat_expand.open[index].heading))
		{
			return index;
		}
	}
	if (!add || goat_expand.count >= GOAT_EXPAND_GROUPS)
		return NONE;
	goat_expand.open[goat_expand.count].tab = goat.tab;
	goat_expand.open[goat_expand.count].page = page;
	goat_expand.open[goat_expand.count].heading = heading;
	return goat_expand.count++;
}

/* (the rows listed, each long group's past its first ones let go of unless
it is open, an expand row after it) */
static void goat_expand_list(void)
{
	static struct goat_row rows[GOAT_MAXIMUM_ROWS];
	short count = goat.count, from = 0, page = goat_expand_page(), index;

	memcpy(rows, goat.rows, sizeof(rows[0]) * (size_t)count);
	goat.count = 0;
	while (from < count)
	{
		short begin = from, end, slot, shown;
		char const *heading = NULL;
		boolean edited = FALSE;

		if (goat_expand_heading(&rows[from]))
		{
			heading = rows[from].heading;
			if (goat.count < GOAT_MAXIMUM_ROWS)
				goat.rows[goat.count++] = rows[from];
			begin = ++from;
		}
		for (end = begin; end < count && !goat_expand_heading(&rows[end]); end++)
			;
		from = end;
		slot = end - begin > GOAT_EXPAND_MOST ? goat_expand_slot(page, heading, FALSE) : NONE;
		shown = goat_expand_shown((short)(end - begin), slot != NONE);
		for (index = begin; index < begin + shown && goat.count < GOAT_MAXIMUM_ROWS - 1; index++)
			goat.rows[goat.count++] = rows[index];
		if (end - begin <= GOAT_EXPAND_MOST || goat.count >= GOAT_MAXIMUM_ROWS)
			continue;
		for (index = (short)(begin + shown); index < end; index++)
		{
			if (rows[index].row && goat_row_edited(&rows[index]))
				edited = TRUE;
		}
		memset(&goat.rows[goat.count], 0, sizeof(goat.rows[goat.count]));
		goat.rows[goat.count].heading = heading;
		goat.rows[goat.count].expand_count = (short)(end - begin);
		goat.rows[goat.count].expand_open = slot != NONE;
		goat.rows[goat.count].expand_edited = edited;
		goat.count++;
	}
}

/* a row listed's expand row (NULL: not one) */
static struct goat_row const *goat_expand_at(short index)
{
	return index >= 0 && index < goat.count && goat.rows[index].expand_count ? &goat.rows[index] : NULL;
}

/* an expand row's cells: its words, its plate's bar while a row it hides
has a change waiting */
static void goat_expand_cell(short index, char const *column, struct menu_table_cell *cell)
{
	struct goat_row const *listed = goat_expand_at(index);
	char text[48];

	if (!listed)
		return;
	cell->edited = (short)listed->expand_edited;
	if (strcmp(column, "label"))
		return;
	goat_expand_words(listed->expand_count, listed->expand_open, text, sizeof(text));
	halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
}

/* the chosen expand row's goat.* bindings: its words and help, no default
(TRUE where they are its own) */
static boolean goat_expand_value(char const *name, char *value, unsigned long size)
{
	struct goat_row const *listed = goat_expand_at(goat.chosen);
	char const *group;

	if (!listed)
		return FALSE;
	group = listed->heading && listed->heading[0] ? listed->heading : "this list";
	if (!strcmp(name, "goat.title"))
		goat_expand_words(listed->expand_count, listed->expand_open, value, size);
	else if (!strcmp(name, "goat.help"))
	{
		if (listed->expand_open)
			snprintf(value, size, "Shows the first %d rows of %s again.", GOAT_EXPAND_SHOWN, group);
		else
			snprintf(value, size, "Shows all %d rows of %s.", (int)listed->expand_count, group);
	}
	else if (!strcmp(name, "goat.default") || !strcmp(name, "goat.edited"))
		value[0] = 0;
	else
		return FALSE;
	return TRUE;
}

static struct menu_scroll goat_scroll;
static short goat_scroll_told = NONE;
static float goat_scroll_pointer_was = -1.0f;

/* whether a row takes the focus on a table of scroll="pixel": any but a
heading */
static int goat_scroll_takes(void *data, short row)
{
	(void)data;
	return row >= 0 && row < goat.count && !goat_row_heading(row);
}

/* whether a row the pointer passes over takes the focus on a table of
scroll="pixel": one that takes it and is not dimmed (a click, a step or a
key still reaches a dimmed one) */
static int goat_scroll_hover_takes(void *data, short row)
{
	struct goat_row const *listed;

	if (!goat_scroll_takes(data, row))
		return FALSE;
	listed = goat_row_at(row);
	return !listed || !goat_row_dimmed(listed);
}

/* the slider the pointer last set (goat.engaged: its row + 1, 0 none),
kept while the pointer is on its row (hover, NONE: off the rows), else
none */
static short goat_engaged_kept(short engaged, short hover)
{
	return (short)(engaged && hover == engaged - 1 ? engaged : 0);
}

/* whether the wheel steps the slider the pointer last set (engaged: its row
+ 1, 0 none): it is the row chosen and the pointer is on it */
static boolean goat_wheel_steps(short engaged, short chosen, short hover)
{
	return engaged > 0 && chosen == engaged - 1 && hover == engaged - 1;
}

/* port: the tab and its row chosen last (pre-PR af62ba7bd's B5): Settings
opened again opens that tab, that row chosen in the middle (restore: just
opened); its model row, else its heading, else its place */
static struct
{
	boolean known, restore;
	short tab, index;
	struct halo_menu_model_row const *row;
	char const *heading;
} goat_memory;

/* the row of rows (count) the memory gives back: the one of its model row,
else of its heading; else the first at its place (index) or past it that
takes the focus, else the last before it; NONE: none takes it */
static short goat_memory_row(struct goat_row const *rows, short count, struct halo_menu_model_row const *row,
	char const *heading, short index, int (*takes)(void *data, short row))
{
	short at, before = NONE;

	for (at = 0; at < count; at++)
	{
		if (takes(NULL, at) && ((row && rows[at].row == row) || (!row && heading && rows[at].heading == heading)))
			return at;
	}
	for (at = 0; at < count; at++)
	{
		if (!takes(NULL, at))
			continue;
		if (at >= index)
			return at;
		before = at;
	}
	return before;
}

/* each frame of a table of scroll="pixel": the tab opened afresh at its
top, its first row chosen; a key's row (keys="extended") chosen and
revealed; a row the engine's focus moved onto (a click, the pointer) chosen;
the view eased; the row under the pointer chosen as it moves or the rows
scroll under it; the focus on the chosen row's slot, or the nearest end's
while it is scrolled out of sight */
static void goat_scroll_frame(struct menu_table_view *view)
{
	short shown = view->shown, focus;
	/* (the focus given the chosen row only while the rows have it, or as
	the tab opens afresh: not taken from the band's search or its link) */
	boolean take = view->focused != NONE || (goat.refocus && !goat.refocus_quiet);

	if (goat_scroll.step != view->step)
		menu_scroll_init(&goat_scroll, goat.count, view->step, view->window);
	else
		menu_scroll_resize(&goat_scroll, goat.count, view->window);
	goat_scroll.takes = goat_scroll_takes;
	goat_scroll.takes_data = NULL;
	if (goat.refocus && goat.count > 0)
	{
		/* (back from a page section's page: its row in the middle) */
		boolean back = goat.section_jump != 0;
		short fit = (short)MAX(1, (short)(view->window / view->step));

		goat.refocus = goat.refocus_quiet = FALSE;
		goat_scroll.chosen = goat_first_row();
		/* port: (Settings opened again: the tab's row it had last, in the
		middle, goat_memory) */
		if (goat_memory.restore && goat_memory.known && goat_memory.tab == goat.tab && !goat.section)
		{
			short at = goat_memory_row(goat.rows, goat.count, goat_memory.row, goat_memory.heading,
				goat_memory.index, goat_scroll_takes);

			if (at != NONE && at != goat_scroll.chosen)
			{
				goat_scroll.chosen = at;
				back = TRUE;
			}
		}
		goat_memory.restore = FALSE;
		menu_scroll_to(&goat_scroll, (float)goat_back_first(back, 0, goat_scroll.chosen, fit) * goat_scroll.step);
		menu_scroll_reveal(&goat_scroll, goat_scroll.chosen);
		goat_scroll.offset = goat_scroll.target;
		goat_scroll_told = NONE;
	}
	else if (view->want != NONE && view->want >= 0 && view->want < goat.count)
	{
		take = TRUE;
		menu_scroll_device(&goat_scroll);
		goat_scroll.chosen = view->want;
		menu_scroll_reveal(&goat_scroll, view->want);
	}
	else if (view->focused != NONE && (short)(goat.first + view->focused) != goat_scroll_told &&
		(ui_widget_port_hover_focused() ? goat_scroll_hover_takes : goat_scroll_takes)(NULL,
			(short)(goat.first + view->focused)))
	{
		goat_scroll.chosen = (short)(goat.first + view->focused);
	}
	menu_scroll_tick(&goat_scroll, view->elapsed, !config_boolean("display.menu_smooth_scroll"));
	goat_scroll.pointer_active = view->pointer >= 0.0f;
	if (goat_scroll.pointer_active)
	{
		short was = goat_scroll.chosen;

		goat_scroll.pointer_y = view->pointer;
		menu_scroll_after_scroll(&goat_scroll, goat_scroll_hover_takes, NULL);
		/* (a row the pointer moved onto that takes the focus sounds once;
		none the wheel brought under it, and one only part in sight that
		the pointer moved onto scrolled whole into sight) */
		if (goat_scroll.entered != MENU_SCROLL_NONE && view->pointer != goat_scroll_pointer_was)
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		goat_scroll.entered = MENU_SCROLL_NONE;
		if (goat_scroll.chosen != was && goat_scroll.chosen == goat_scroll.hover &&
			view->pointer != goat_scroll_pointer_was)
			menu_scroll_reveal(&goat_scroll, goat_scroll.chosen);
	}
	goat_scroll_pointer_was = view->pointer;
	goat.engaged = goat_engaged_kept(goat.engaged, goat_scroll.pointer_active ? goat_scroll.hover : NONE);
	if (goat.count && (goat_scroll.chosen == MENU_SCROLL_NONE || !goat_scroll_takes(NULL, goat_scroll.chosen)))
		menu_scroll_step(&goat_scroll, 1, goat_scroll_takes, NULL);
	goat.first = menu_scroll_first(&goat_scroll);
	goat.chosen = (short)PIN(goat_scroll.chosen != MENU_SCROLL_NONE ? goat_scroll.chosen : 0, 0,
		MAX(0, goat.count - 1));
	focus = (short)PIN(goat.chosen - goat.first, 0, MAX(0, shown - 1));
	goat_scroll_told = (short)(goat.first + focus);
	if (take)
		view->focus = focus;
	view->count = goat.count;
	view->first = goat.first;
	view->chosen = goat.count ? goat.chosen : NONE;
	view->shift = menu_scroll_shift(&goat_scroll);
	view->offset = goat_scroll.offset;
	view->content = goat_scroll.content;
	/* port: (the tab's row chosen, kept for Settings opening again) */
	if (goat.count && !goat.section && !goat_searching() && goat_row_at(goat.chosen))
	{
		goat_memory.known = TRUE;
		goat_memory.tab = goat.tab;
		goat_memory.index = goat.chosen;
		goat_memory.row = goat.rows[goat.chosen].row;
		goat_memory.heading = goat.rows[goat.chosen].heading;
	}
}

/* a d-pad step of the chosen row (+1 down) on a table of scroll="pixel":
the next row that takes it, no further than the ends (no wrap), revealed;
always taken, so that the engine's focus does not wrap round */
static int goat_scroll_step(short vertical)
{
	if (goat_scroll.step <= 0.0f)
		return FALSE;
	menu_scroll_device(&goat_scroll);
	menu_scroll_step(&goat_scroll, vertical, goat_scroll_takes, NULL);
	return TRUE;
}

/* the wheel's notches (+ down; the table's wheel="" rows each already): the
slider the pointer last set a step a notch (+ up its track), while it is the
row chosen and the pointer is still on it (goat_wheel_steps, pre-PR
af62ba7bd's R581); else the view scrolled alone, the row chosen kept */
static void goat_scroll_wheel(float notches)
{
	struct goat_row const *listed = goat.engaged ? goat_row_at((short)(goat.engaged - 1)) : NULL;

	if (listed && !goat.typing && notches != 0.0f && goat_wheel_steps(goat.engaged, goat.chosen, goat_scroll.hover) &&
		!goat_row_dimmed(listed))
	{
		if (goat_slider_step(listed, (short)(notches > 0.0f ? 1 : -1)))
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		return;
	}
	if (goat_scroll.step > 0.0f)
		menu_scroll_wheel(&goat_scroll, notches, 1.0f);
}

/* the view put at offset at once (its thumb dragged) */
static void goat_scroll_to(float offset)
{
	if (goat_scroll.step <= 0.0f)
		return;
	menu_scroll_to(&goat_scroll, offset);
	goat_scroll.offset = goat_scroll.target;
}

/* each frame: X released, the RESET it held back taken, unless it stepped
a slider while held or the row chosen changed (goat_hold) */
static void goat_hold_frame(void)
{
	struct goat_row const *listed;

	if (!goat_hold.reset_waiting || goat_x_held())
		return;
	goat_hold.reset_waiting = FALSE;
	listed = goat_row_at(goat_hold.reset_row);
	if (!goat_hold.stepped && goat_hold.reset_row == goat.chosen && listed && goat_row_edited(listed) &&
		listed->row->setting && !strcmp(listed->row->setting, goat_hold.reset_setting))
	{
		settings_pending_remove(listed->row->setting);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
	}
}

static void goat_update(struct menu_table_view *view)
{
	short shown = view->shown;
	short focused = view->focused;

	goat_list();
	goat_bind_frame();
	goat_hold_frame();
	goat_type_frame();
	/* (a table of scroll="pixel"'s: goat_scroll_frame) */
	if (view->step > 0.0f)
	{
		goat_scroll_frame(view);
		return;
	}
	if (goat.refocus && shown > 0 && goat.count > 0)
	{
		boolean back = goat.section_jump != 0;

		goat.refocus = FALSE;
		goat.chosen = goat_first_row();
		goat.first = goat_back_first(back, (short)MAX(0, goat.chosen - shown + 1), goat.chosen, shown);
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
	{
		goat_help_cell(index, column, cell);
		goat_section_cell(index, column, cell);
		goat_expand_cell(index, column, cell);
		return;
	}
	if (listed->bind_kind != GOAT_BIND_NONE)
	{
		goat_bind_cell(listed, column, focused, cell);
		return;
	}
	if (!strcmp(column, "label"))
	{
		char id[GOAT_PIN_LENGTH];

		snprintf(text, sizeof(text), "%s", goat_label(listed->page, listed->row));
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
		cell->editing = (short)(goat.typing == index + 1 && goat_field_typing());
		if (goat_row_page(listed))
			cell->opens = MENU_TABLE_OPENS_PAGE;
		else if (goat_choice_listed(listed))
			cell->opens = MENU_TABLE_OPENS_LIST;
		/* (a change waiting to a setting that takes effect when the game
		starts again, the model's restart: its RESTART badge) */
		if (listed->row->restart && goat_row_edited(listed))
			halo_menus_utf16("RESTART", cell->badge, MENU_TABLE_BADGE_LENGTH);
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
	goat_expand.count = 0;
	goat_pins_read();
	/* port: (the tab it had last, goat_memory; PINNED only with a pin) */
	goat.tab = goat_memory.known ? goat_memory.tab : GOAT_TAB_PINNED;
	if (goat.tab == GOAT_TAB_PINNED && goat_pins.pinned_count <= 0)
		goat.tab = GOAT_TAB_PINNED + 1;
	/* (VR's tab out of the headset: the first) */
	if (!goat_tab_shown(goat.tab))
		goat.tab = GOAT_TAB_PINNED + 1;
	goat_memory.restore = TRUE;
	goat.refocus = TRUE;
	goat_help_reset(&goat_help_at);
	goat.section = goat.section_jump = 0;
	goat.typing = goat.undo_row = 0;
	goat.keyboard_up = FALSE;
	goat_search.typed[0] = 0;
	goat_notice_clear();
	goat_notice_migrated();
	goat_bind_reset();
}

/* whether a heading is the way back: a page section's page's first heading,
its crumb ("< DISPLAY"), while that page is open */
static boolean goat_heading_backs(short section, char const *heading, char const *crumb)
{
	return section && heading && heading == crumb;
}

/* a click or a tap on a heading's words (the table's heading_click): the
crumb goes back to its tab, as B does; go FALSE, only whether it would */
static int goat_heading_click(short index, int go)
{
	if (index < 0 || index >= goat.count ||
		!goat_heading_backs(goat.section, goat.rows[index].heading, goat_section_crumb_text))
		return FALSE;
	if (!go)
		return TRUE;
	if (!goat_section_back(&goat.section, &goat.section_jump))
		return FALSE;
	/* (a number being typed let go of, as B lets it go: the page's rows
	rebuilt, its place could be another slider's) */
	if (goat.typing)
	{
		text_field_end(FALSE);
		goat.typing = 0;
	}
	goat.refocus = TRUE;
	platform_log("menus: GOAT settings: section page closed");
	ui_play_audio_feedback_sound(SOUND_BACK);
	return TRUE;
}

struct menu_table_source const pc_menu_goat_source =
{
	goat_update, goat_heading, goat_cell, goat_opened, NULL, goat_scroll_step, goat_scroll_wheel, goat_scroll_to,
	goat_drag, goat_heading_click,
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
		{
			halo_menus_utf16(bind_value, cell->text, MENU_TABLE_TEXT_LENGTH);
			cell->opens = MENU_TABLE_OPENS_REVERT;
		}
		return;
	}
	found = goat_pending_row(index, &listed);
	if (!strcmp(column, "label"))
		snprintf(text, sizeof(text), "%s", found ? goat_label(listed.page, listed.row) : settings_pending.entries[index].name);
	else if (!strcmp(column, "value"))
	{
		text[0] = 0;
		if (found)
			goat_value_text(&listed, text, sizeof(text));
		if (!text[0] || !strcmp(text, GOAT_OPENS))
			snprintf(text, sizeof(text), "%s", settings_pending.entries[index].value);
		cell->opens = MENU_TABLE_OPENS_REVERT;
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

/* ---- the row source goat.choices (screens/goat_choices.xml): a choice's
values, one a row, as the row that opened it words them */

static void goat_choices_update(struct menu_table_view *view)
{
	struct pc_menu_setting *setting;
	short current = goat_choice_index(&goat.choices_row, &setting);
	short count = setting ? setting->value_count : 0;
	short shown = view->shown;
	short focused = view->focused;

	if (goat.choices_fresh && shown > 0)
	{
		/* (as it opens: the value it has chosen, in the middle) */
		goat.choices_fresh = FALSE;
		goat.choices_chosen = (short)(current == NONE ? 0 : current);
		goat.choices_first = goat_choices_first(goat.choices_chosen, shown, count);
		view->focus = (short)(goat.choices_chosen - goat.choices_first);
		focused = NONE;
	}
	else if (focused != NONE && focused == shown - 1 && goat.choices_first + shown < count && list_scrolls_at_end())
	{
		goat.choices_first++;
		view->focus = --focused;
	}
	else if (focused == 0 && goat.choices_first > 0 && list_scrolls_at_end())
	{
		goat.choices_first--;
		view->focus = ++focused;
	}
	goat.choices_first = (short)PIN(goat.choices_first, 0, MAX(0, count - shown));
	if (focused != NONE && focused >= 0 && focused < shown)
		goat.choices_chosen = (short)(goat.choices_first + focused);
	goat.choices_chosen = (short)PIN(goat.choices_chosen, 0, MAX(0, count - 1));
	view->count = count;
	view->first = goat.choices_first;
	view->chosen = count ? goat.choices_chosen : NONE;
}

/* a choice pop-up's pill on its default value (pre-PR af62ba7bd's) */
#define GOAT_DEFAULT_BADGE "DEFAULT"

/* a shield color's swatch, 0xRRGGBBAA, from its 0 to 1 channels */
static unsigned long goat_swatch(real red, real green, real blue)
{
	return (unsigned long)PIN(red * 255.0f + 0.5f, 0.0f, 255.0f) << 24 |
		(unsigned long)PIN(green * 255.0f + 0.5f, 0.0f, 255.0f) << 16 |
		(unsigned long)PIN(blue * 255.0f + 0.5f, 0.0f, 255.0f) << 8 | 0xFFUL;
}

/* a value's cell: its word, as the row shows it; one that cannot be
chosen dimmed; the default's pill, and a shield color's swatch */
static void goat_choices_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	struct pc_menu_setting *setting;
	char text[96];

	(void)focused;
	cell->frame = NONE;
	goat_choice_index(&goat.choices_row, &setting);
	if (!setting || index < 0 || index >= setting->value_count || strcmp(column, "value"))
		return;
	goat_choice_word(&goat.choices_row, setting, index, text, sizeof(text));
	halo_menus_utf16(text, cell->text, MENU_TABLE_TEXT_LENGTH);
	cell->disabled = (short)!goat_choices_takes(setting, index);
	if (index == goat_choice_default(setting))
		halo_menus_utf16(GOAT_DEFAULT_BADGE, cell->badge, MENU_TABLE_BADGE_LENGTH);
	{
		real_rgb_color color;

		if (!strcmp(setting->setting, "display.shield_color") && shield_color_named(setting->values[index], &color))
			cell->swatch = goat_swatch(color.red, color.green, color.blue);
	}
}

struct menu_table_source const pc_menu_goat_choices_source =
{
	goat_choices_update, goat_changes_heading, goat_choices_cell, NULL,
};

/* the changes waiting written, as APPLY writes them (the profile edited
still): TRUE if Settings stays up, as pre-PR af62ba7bd's OK did: a display
change asks KEEP or REVERT over it, a setting not written is still
waiting, or a change saved applies at restart (the band saying so) */
static boolean goat_save(struct widget_instance *settings, struct event_record *event, int *deleted, boolean leaving)
{
	short restart = goat_restart_pending();
	boolean stays;

	*deleted = FALSE;
	/* (B's SAVE: KEEP leaves Settings after, as pre-PR af62ba7bd's did) */
	goat_keep.leave = leaving;
	/* (a display change: set for this run alone, config.toml's written only
	on KEEP, and the question asked over this screen, KEEP or REVERT; the
	other changes written as ever) */
	if (goat_keep_take())
		goat_keep_hold();
	settings_pending_write(FALSE);
	stays = goat_not_saved_stay();
	if (!stays)
	{
		stays = goat_restart_stay(restart);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
	}
	/* (KEEP leaves only if nothing else keeps Settings up: a setting not
	written still waiting, or the restart's notice, is not dropped unseen) */
	goat_keep.leave = leaving && !stays;
	return (goat_keep.count && goat_keep_open(settings, event, deleted)) || stays;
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
/* A on an expand row: its group opened, the focus staying on the row (SHOW
FEWER now, at the group's end); or shut, the focus on the row after the
first ones (TRUE: an expand row's, done) */
static boolean goat_expand_toggle(short index)
{
	struct goat_row const *listed = goat_expand_at(index);
	char const *heading;
	short slot, at, begin;
	boolean was_open;

	if (!listed)
		return FALSE;
	heading = listed->heading;
	was_open = listed->expand_open;
	for (begin = index; begin > 0 && !goat_row_heading((short)(begin - 1)); begin--)
		;
	slot = goat_expand_slot(goat_expand_page(), heading, !was_open);
	at = index;
	if (was_open && slot != NONE)
	{
		for (at = slot; at + 1 < goat_expand.count; at++)
			goat_expand.open[at] = goat_expand.open[at + 1];
		goat_expand.count--;
		at = (short)(begin + GOAT_EXPAND_SHOWN);
	}
	platform_log("menus: GOAT settings: %s %s", heading ? heading : "this list",
		was_open ? "shows its first rows" : "shows all its rows");
	goat_list();
	at = (short)PIN(at, 0, MAX(0, goat.count - 1));
	goat.chosen = at;
	goat_scroll.chosen = at;
	menu_scroll_reveal(&goat_scroll, at);
	ui_play_audio_feedback_sound(SOUND_CURSOR);
	return TRUE;
}

int pc_menu_goat_value(char const *name, char *value, unsigned long size)
{
	struct goat_row const *listed = goat_row_at(goat.chosen);

	value[0] = 0;
	if (!strncmp(name, "goat.keep_", 10))
		return goat_keep_value(name, value, size);
	if (!strcmp(name, "goat.can_restart"))
		return goat_restart_value(value, size);
	/* (PIN's: the chosen row has a pin id, so R3 can pin it) */
	if (!strcmp(name, "goat.can_pin"))
	{
		char id[GOAT_PIN_LENGTH];

		if (goat_pin_id(listed, id, sizeof(id)))
			snprintf(value, size, "1");
		return value[0] != 0;
	}
	if (goat_expand_value(name, value, size))
		return value[0] != 0;
	if (goat_notice_value(name, value, size))
		return value[0] != 0;
	if (goat_bind_value(listed, name, value, size))
		return value[0] != 0;
	if (goat_help_value(name, value, size))
		return value[0] != 0;
	if (goat_section_value(name, value, size))
		return value[0] != 0;
	/* (none while searching: the rows found are every tab's, so no tab is
	drawn as the current one; choosing one clears the search) */
	if (!strcmp(name, "goat.tab"))
		snprintf(value, size, "%s", goat_searching() ? "" : goat_tab_ids[PIN(goat.tab, 0, GOAT_TAB_COUNT - 1)]);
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
	/* (VR's tab shown: goat_tab_shown) */
	else if (!strcmp(name, "goat.vr"))
	{
		if (goat_tab_shown(GOAT_TAB_VR))
			snprintf(value, size, "1");
	}
	else if (!strcmp(name, "goat.pins"))
	{
		if (goat_pins_shown())
			snprintf(value, size, "1");
	}
	/* (the table's rows a wheel notch: display.menu_scroll_speed) */
	else if (!strcmp(name, "goat.menu.wheel"))
		snprintf(value, size, "%ld", (long)PIN(config_integer("display.menu_scroll_speed"), 1, 5));
	else if (!strcmp(name, "goat.edited"))
	{
		if (goat_row_edited(listed))
			snprintf(value, size, "1");
	}
	else if (!strcmp(name, "goat.title"))
		snprintf(value, size, "%s", listed ? goat_label(listed->page, listed->row) : "");
	else if (!strcmp(name, "goat.help"))
	{
		if (listed && goat_help(listed->page, listed->row))
			goat_notice_help_note(goat_help(listed->page, listed->row), listed->row->note, value, size);
		goat_help_reason_first(listed, value, size);
		goat_help_more(listed, FALSE, value, size);
		goat_notice_help_first(value, size);
		goat_help_lit(value, size);
	}
	/* (what the plate's pin mark is: the chosen row's pin, and the key and
	the click that pin it or unpin it; none for a row with no pin) */
	else if (!strcmp(name, "goat.pin_note"))
	{
		char id[GOAT_PIN_LENGTH];

		if (goat_pin_id(listed, id, sizeof(id)))
		{
			char const *key = halo_keyboard_prompts() ? "/" : "R3";

			goat_pins_read();
			if (goat_pins_has(id))
				snprintf(value, size, "Pinned: on PINNED, the first tab. %s or a click on the pin mark unpins it.", key);
			else
				snprintf(value, size, "Pin mark: %s or a click on it pins this to PINNED, the first tab.", key);
		}
	}
	/* (the chosen row's default, on the panel's line under its title) */
	else if (!strcmp(name, "goat.default"))
	{
		goat_help_more(listed, TRUE, value, size);
		goat_help_lit(value, size);
	}
	else if (!strcmp(name, "goat.changed"))
	{
		if (settings_pending.count > 0)
			snprintf(value, size, "1");
	}
	else if (!strcmp(name, "goat.pending"))
		goat_pending_words(settings_pending.count, goat_restart_pending(), value, size);
	else if (!strcmp(name, "goat.empty"))
	{
		if (!goat.count && goat_searching())
			snprintf(value, size, "No setting matches \"%s\".", goat_search.typed);
		else if (!goat.count)
			snprintf(value, size, "No settings here on this machine.");
	}
	else if (!strcmp(name, "goat.search"))
		snprintf(value, size, "%s", goat_search.typed);
	return value[0] != 0;
}

/* the index in goat.rows of the table's row an action is for: row, its
place on the table (screen_action_row, from the first shown), or NONE for
the chosen one */
static short goat_action_index(short row, short first, short chosen)
{
	return row == NONE ? chosen : (short)(first + row);
}

/* an action of GOAT Settings' ("goat <what>"; row: the table's row it is
for, its place on the table, NONE for the chosen one): FALSE if it did
nothing */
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
	/* (while a number is typed in its field: B lets go of it, on the
	screen still; a tab's lets go of it; APPLY keeps it first; A or a click
	on its row keeps it, elsewhere keeps it and goes on; the rest waits) */
	if (goat_field_typing())
	{
		switch (goat_typing_gate(name))
		{
		case GOAT_TYPING_BACK:
			text_field_end(FALSE);
			goat.typing = 0;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		case GOAT_TYPING_DROP:
			text_field_end(FALSE);
			goat.typing = 0;
			break;
		case GOAT_TYPING_KEEP:
			text_field_end(TRUE);
			break;
		case GOAT_TYPING_ROW:
		{
			/* (the row typed, read before text_field_end: its goat_typed
			clears goat.typing) */
			short typed = (short)(goat.typing - 1);

			index = goat_action_index(row, goat.first, goat.chosen);
			text_field_end(TRUE);
			if (index == typed || index < 0)
				return TRUE;
			break;
		}
		default:
			return TRUE;
		}
	}
	if (!strncmp(name, "goat tab ", 9))
	{
		for (index = 0; index < GOAT_TAB_COUNT; index++)
		{
			/* (VR's, out of the headset, not: goat_tab_shown) */
			if (!strcmp(name + 9, goat_tab_ids[index]) && goat_tab_shown(index))
			{
				/* (a tab chosen while searching: its own rows again) */
				if (goat_searching())
				{
					goat_search.typed[0] = 0;
					goat.refocus = TRUE;
				}
				if (goat.tab != index)
				{
					goat.tab = index;
					goat.refocus = TRUE;
					goat_help_reset(&goat_help_at);
					goat.section = goat.section_jump = 0;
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
		/* (a search's rows: the tab's again, the search cleared) */
		if (goat_searching())
		{
			goat_search.typed[0] = 0;
			goat.refocus = TRUE;
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		/* (on a HELP page past TOPICS: back a page) */
		if (goat.tab == GOAT_TAB_HELP && goat_help_back_page(&goat_help_at))
		{
			goat.refocus = TRUE;
			platform_log("menus: GOAT settings: help page %s", goat_help_page_of(&goat_help_at)->id);
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
		/* (on a page section's page: back to the row that opened it) */
		if (goat_section_back(&goat.section, &goat.section_jump))
		{
			goat.refocus = TRUE;
			platform_log("menus: GOAT settings: section page closed");
			ui_play_audio_feedback_sound(SOUND_BACK);
			return TRUE;
		}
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
	if (!strcmp(name, "goat restart"))
		return goat_restart_now();
	/* (Y with none waiting: nothing, the key held, as pre-PR af62ba7bd's
	key-only APPLY: a second press neither leaves nor reaches another key's
	use) */
	if (!strcmp(name, "goat apply"))
	{
		if (!settings_pending.count)
			return TRUE;
		goat_save(widget, event, deleted, FALSE);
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
			if (goat_save(settings, event, &settings_deleted, TRUE))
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
		/* (a pop-up over Settings, which stays as it is under it) */
		menu_table_list_anchor = 0;
		if (!menu_screen_open_named(widget, event, "goat_changes", deleted))
			platform_log("menus: GOAT settings: there is no screen screens/goat_changes");
		return TRUE;
	}
	/* (A on a choice's value in its pop-up: kept as a change, unless it is
	the setting's own, and the pop-up closed) */
	if (!strcmp(name, "goat choose"))
	{
		struct pc_menu_setting *setting;

		goat_choice_index(&goat.choices_row, &setting);
		index = (short)(row == NONE ? goat.choices_chosen : goat.choices_first + row);
		if (!goat_choices_takes(setting, index))
		{
			ui_play_audio_feedback_sound(SOUND_ERROR);
			return TRUE;
		}
		goat_choice_take(setting, index);
		ui_play_audio_feedback_sound(SOUND_CURSOR);
		menu_tags_back(widget, event, &widget_deleted);
		*deleted = widget_deleted;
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
	/* (its OK: the question (in the changes' place, a screen opened from a
	pop-up closing it) closed, every change let go of, or saved as APPLY
	saves them, KEEP or REVERT asked over Settings for a display change) */
	if (!strcmp(name, "goat changes revert ok") || !strcmp(name, "goat changes save ok"))
	{
		boolean save = !strcmp(name, "goat changes save ok");
		struct widget_instance *settings = goat_question_close(widget, event, deleted);
		int settings_deleted = FALSE;

		if (!settings)
			return TRUE;
		platform_log(save ? "menus: GOAT settings: %d changes saved" : "menus: GOAT settings: %d changes reverted",
			(int)settings_pending.count);
		if (!save)
		{
			settings_pending_clear();
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		}
		if (save)
			goat_save(settings, event, &settings_deleted, FALSE);
		return TRUE;
	}
	/* (A, or a click, on a HELP row with a link: its page) */
	if ((!strcmp(name, "goat row") || !strcmp(name, "goat pick")) && goat.tab == GOAT_TAB_HELP)
	{
		index = goat_action_index(row, goat.first, goat.chosen);
		if (!goat_help_row(index))
			return FALSE;
		if (goat_help_open_line(&goat_help_at, (short)(goat.rows[index].help - 1)))
		{
			goat.refocus = TRUE;
			platform_log("menus: GOAT settings: help page %s", goat_help_page_of(&goat_help_at)->id);
			ui_play_audio_feedback_sound(SOUND_FORWARD);
		}
		return TRUE;
	}
	/* (a click on a page section's page's first heading, the way back: back,
	as B) */
	index = goat_action_index(row, goat.first, goat.chosen);
	if (!strcmp(name, "goat row") && goat_heading_click(index, TRUE))
		return TRUE;
	/* (A, or a click, on a page section's row: its page) */
	index = goat_action_index(row, goat.first, goat.chosen);
	if ((!strcmp(name, "goat row") || !strcmp(name, "goat pick")) && goat_section_row(index))
	{
		goat.section = goat.rows[index].section;
		goat.section_jump = 0;
		goat.refocus = TRUE;
		platform_log("menus: GOAT settings: section page %s", goat_section_row(index)->title);
		ui_play_audio_feedback_sound(SOUND_FORWARD);
		return TRUE;
	}
	/* (A, or a click, on a long group's SHOW ALL or SHOW FEWER) */
	if ((!strcmp(name, "goat row") || !strcmp(name, "goat pick")) && goat_expand_toggle(goat_action_index(row, goat.first, goat.chosen)))
		return TRUE;
	listed = goat_row_at(goat_action_index(row, goat.first, goat.chosen));
	if (!listed)
		return FALSE;
	if (listed->bind_kind != GOAT_BIND_NONE)
		return goat_bind_action(listed, name);
	if (!strcmp(name, "goat reset"))
	{
		/* (X: the row's change waiting let go of) */
		if (!goat_row_edited(listed))
			return FALSE;
		/* (the controller's X: as it is released, unless it stepped a
		slider ten steps while held, goat_hold_frame) */
		if (goat_x_held())
		{
			goat_hold.reset_waiting = TRUE;
			goat_hold.stepped = FALSE;
			goat_hold.reset_row = goat.chosen;
			snprintf(goat_hold.reset_setting, sizeof(goat_hold.reset_setting), "%s",
				listed->row->setting ? listed->row->setting : "");
			return TRUE;
		}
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
	/* (Left, Right, A or a click on a dimmed row: an error, the key taken) */
	if (goat_row_dimmed(listed) && goat_dimmed_takes(name))
	{
		ui_play_audio_feedback_sound(SOUND_ERROR);
		return TRUE;
	}
	if (!strcmp(name, "goat pick"))
	{
		boolean slider = goat_slider(listed) != NULL;

		/* (a click or a tap along the row's bar; elsewhere on it, as A) */
		if (menu_table_control_pick == NONE)
			return pc_menu_goat_action(widget, event, "goat row", row, deleted);
		/* (a double click on a slider's bar, or Ctrl and a click: its number
		typed, a double click's first click undone; a choice bar's second
		click nothing more) */
		if (goat_click_types(slider, menu_table_control_pick, goat_step_scale() == MENU_READOUT_FINE))
		{
			if (menu_table_control_pick == MENU_TABLE_CONTROL_TYPED)
				goat_undo_click(listed);
			goat.undo_row = 0;
			goat_type_begin(widget, listed);
			return TRUE;
		}
		if (menu_table_control_pick == MENU_TABLE_CONTROL_TYPED)
			return TRUE;
		/* (a click on a slider's bar: the bar moved there at once, its
		change before kept for a double click) */
		if (slider)
			goat_undo_keep(listed);
		if (goat_pick(listed, menu_table_control_pick))
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (!strcmp(name, "goat left") || !strcmp(name, "goat right"))
	{
		short step = (short)(!strcmp(name, "goat left") ? -1 : 1);
		struct pc_menu_setting *setting;
		boolean wrap;

		goat_choice_index(listed, &setting);
		wrap = setting && goat_choice_wraps(setting->value_count, goat_choice_bar(listed, setting));
		if (goat_choice_step(listed, step, wrap) || goat_slider_step(listed, step))
			ui_play_audio_feedback_sound(SOUND_CURSOR);
		return TRUE;
	}
	if (!strcmp(name, "goat row"))
	{
		char const *page;
		struct pc_menu_setting *setting;

		goat_choice_index(listed, &setting);
		/* (a choice of many values: its values in a pop-up over Settings,
		screens/goat_choices.xml) */
		if (setting && goat_choice_listed(listed))
		{
			goat.choices_row = *listed;
			goat.choices_fresh = TRUE;
			if (!menu_screen_open_named(widget, event, "goat_choices", deleted))
				platform_log("menus: GOAT settings: there is no screen screens/goat_choices");
			return TRUE;
		}
		if (setting)
		{
			if (goat_choice_step(listed, 1, goat_choice_wraps(setting->value_count, goat_choice_bar(listed, setting))))
				ui_play_audio_feedback_sound(SOUND_CURSOR);
			return TRUE;
		}
		/* (A on a slider: its number typed, A again keeps it) */
		if (goat_slider(listed))
		{
			goat_type_begin(widget, listed);
			return TRUE;
		}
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

/* ---- restart (pre-PR af62ba7bd's BACKLOG B2). The band counts the changes
waiting that apply at restart; APPLY that saved one stays and says so, and
RESTART NOW (RT) starts the game again where dlss_addon.c's may (at the
menus, no game played nor hosted). ---- */

int pc_menu_restart_allowed(void);

/* a change that applies at restart was saved this run */
static boolean goat_restart_owed;

/* the band's words for the changes waiting: their count, then those of
them that apply at restart (empty: none waiting) */
static void goat_pending_words(short count, short restart, char *value, unsigned long size)
{
	value[0] = 0;
	if (count <= 0)
		return;
	snprintf(value, size, "%d CHANGE%s", (int)count, count == 1 ? "" : "S");
	if (restart > 0)
		snprintf(value + strlen(value), size - strlen(value), " \302\267 %d AT RESTART", (int)restart);
}

/* the band's notice after APPLY saved restart changes (NULL: none saved):
whether the game may start again now */
static char const *goat_restart_notice(short restart, boolean allowed)
{
	if (restart <= 0)
		return NULL;
	return allowed ? "SAVED: RESTART TO APPLY" : "SAVED: APPLIES AT NEXT START";
}

/* the changes waiting that apply at restart: the settings of the model's
rows marked so, each once (two rows of one setting one change) */
static short goat_restart_pending(void)
{
	struct halo_menu_model const *model = menu_engine_model();
	short count = 0, seen[16];
	long index;

	for (index = 0; model && settings_pending.count && index < model->row_count; index++)
	{
		struct halo_menu_model_row const *row = &model->rows[index];
		short pending, earlier;

		if (!row->restart || !row->setting)
			continue;
		pending = settings_pending_find(row->setting);
		for (earlier = 0; pending != NONE && earlier < count; earlier++)
		{
			if (seen[earlier] == pending)
				pending = NONE;
		}
		if (pending != NONE && count < (short)NUMBEROF(seen))
			seen[count++] = pending;
	}
	return count;
}

/* after APPLY's writes (all written): restart's changes among them keep
Settings up, the band saying so (FALSE: none) */
static boolean goat_restart_stay(short restart)
{
	char const *notice = goat_restart_notice(restart, goat_restart_can() != 0);

	if (!notice)
		return FALSE;
	goat_restart_owed = TRUE;
	goat_notice_set(notice);
	platform_log("menus: GOAT settings APPLY: %d at restart", (int)restart);
	return TRUE;
}

/* whether RESTART NOW can start the game again: on Linux and Windows,
whose update_relaunch does (macOS's and iOS's host does not, Android's has
none), out of a game, and with no change waiting that the restart would
drop */
static boolean goat_restart_can(void)
{
#if !defined(HALO_ANDROID) && !defined(HALO_MACOS)
	return pc_menu_restart_allowed() && settings_pending.count == 0;
#else
	return FALSE;
#endif
}

/* goat.can_restart: RESTART NOW's, while a saved change waits for it and
the game may start again */
static boolean goat_restart_value(char *value, unsigned long size)
{
	if (goat_restart_owed && goat_restart_can())
		snprintf(value, size, "1");
	return value[0] != 0;
}

/* RESTART NOW: the game started again (as dlss_addon_restart does); returns
only if it could not be, the band saying so */
static boolean goat_restart_now(void)
{
	if (!goat_restart_owed || !goat_restart_can())
		return FALSE;
#if !defined(HALO_ANDROID) && !defined(HALO_MACOS)
	{
		int update_relaunch(void);
		void report_session_handover(int leaving);

		platform_log("menus: GOAT settings: restarting the game");
		report_session_handover(1);
		if (update_relaunch())
			exit(EXIT_SUCCESS);
		report_session_handover(0);
	}
#endif
	platform_log("menus: GOAT settings: the game could not be restarted");
	goat_notice_set("COULD NOT RESTART: QUIT AND START AGAIN");
	ui_play_audio_feedback_sound(SOUND_ERROR);
	return TRUE;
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

/* the help's *words* lit white (pre-PR Settings', user 2026-11-24 item 9:
its default and the player's value): each pair of stars about them, the
first before a letter and the second after one, made the mark that lights
words (U+E000, draw_string.c's DRAW_STRING_PORT_LIT); a star alone, or one
with a space after it, stays a star */
static void goat_help_lit(char *value, unsigned long size)
{
	char lit[1024];
	unsigned long at = 0, index, close;

	for (index = 0; value[index] && at + 4 < sizeof(lit); index++)
	{
		char const *next = value[index] == '*' ? strchr(value + index + 1, '*') : NULL;

		/* (both marks' room, and a letter's, kept before the first) */
		if (next && value[index + 1] != ' ' && value[index + 1] != '*' && next[-1] != ' ' &&
			at + 7 < sizeof(lit))
		{
			unsigned long letter;

			close = (unsigned long)(next - value);
			lit[at++] = '\xEE'; lit[at++] = '\x80'; lit[at++] = '\x80';
			for (letter = index + 1; letter < close && at + 4 < sizeof(lit); letter++)
				lit[at++] = value[letter];
			lit[at++] = '\xEE'; lit[at++] = '\x80'; lit[at++] = '\x80';
			index = close;
			continue;
		}
		lit[at++] = value[index];
	}
	lit[at] = 0;
	/* (cut to the value's size at a character's start, no mark cut in two) */
	if (size && at >= size)
	{
		at = size - 1;
		while (at > 0 && ((unsigned char)lit[at] & 0xC0) == 0x80)
			at--;
		lit[at] = 0;
	}
	snprintf(value, size, "%s", lit);
}

/* a line added to the help (after a space) */
static void goat_help_add(char *value, unsigned long size, char const *line)
{
	unsigned long at = strlen(value);

	if (!line[0] || at + 2 >= size)
		return;
	snprintf(value + at, size - at, "%s%s", at ? " " : "", line);
}

/* a choice's word without the model's best marker at its end (" (BEST)",
tools/port_settings.py's anti-aliasing words): GOAT shows the words as the
earlier Settings did, SMAA, not SMAA (BEST); a word that is the marker alone
is kept */
static void goat_word_unmarked(char *text)
{
	static char const mark[] = " (BEST)";
	unsigned long length = strlen(text), cut = sizeof(mark) - 1;

	if (length > cut && !strcmp(text + length - cut, mark))
		text[length - cut] = 0;
}

/* a choice's value's shown word (UTF-8): the model's, else the value's own,
without the best marker (goat_word_unmarked) */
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
			goat_word_unmarked(text);
			return;
		}
	}
}

/* the help's lines before the row's own (the panel's lines cut its end): a
value hand-set in config.toml the row cannot show (none while a change
waits), then its default and whether the player set it */
static void goat_help_more(struct goat_row const *listed, boolean on_default, char *value, unsigned long size)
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
	if (!on_default && !settings_pending_value(key) && setting_text(key, stored, sizeof(stored), FALSE))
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
	/* (the default's and the player's value's words lit: goat_help_lit) */
	if (word[0])
	{
		char marked[100];

		snprintf(marked, sizeof(marked), "*%s*", word);
		snprintf(word, sizeof(word), "%s", marked);
		if (shown[0])
		{
			snprintf(marked, sizeof(marked), "*%s*", shown);
			snprintf(shown, sizeof(shown), "%s", marked);
		}
	}
	/* (the default on its own line, goat.default; the help says whether the
	player set it, but not over a value the row cannot show: its line says
	what was set) */
	if (on_default)
	{
		goat_notice_default(word, shown, FALSE, value, size);
		return;
	}
	goat_notice_set_by_you(word, shown, set_by_you && !more[0], line, sizeof(line));
	goat_help_add(more, sizeof(more), line);
	if (more[0])
	{
		goat_help_add(more, sizeof(more), value);
		snprintf(value, size, "%s", more);
	}
}
