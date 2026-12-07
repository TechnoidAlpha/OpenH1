/*
GOAT_HELP.INC

GOAT Settings' HELP tab (goat_settings.inc includes it): its pages, linked
as a web page's are. Each page is a few short rows under its title; the
panel says what the row chosen is about, and a row with a link (its value
an arrow) opens that page, B going back a page, on the row that opened it.

A change to what a feature of Settings does changes its page here in the
same commit; a feature added gets its rows (and a page of its own, linked
from TOPICS, if it is more than a row), and a feature taken away takes its
rows with it.
*/

/* a page's row: its words, what the panel says of it, and the page it
opens (its id; NULL: none) */
struct goat_help_line
{
	char const *label;
	char const *text;
	char const *link;
};

/* a page: its id (as links name it), its title (the heading over its rows,
and the crumb's) and its rows */
struct goat_help_page
{
	char const *id;
	char const *title;
	struct goat_help_line const *lines;
	short count;
};

static struct goat_help_line const goat_help_topics[] =
{
	{ "MOVING AROUND", "Tabs, rows, headings, dimmed rows and going back.", "moving" },
	{ "KEYBOARD", "The keyboard's own keys on Settings.", "keyboard" },
	{ "CHANGES & SAVING", "How a change is marked, kept, undone and saved.", "changes" },
	{ "PINS", "Keeping the settings you use most on a tab of their own.", "pins" },
	{ "SLIDERS & CHOICES", "Sliders, choices, and lists of values.", "sliders" },
	{ "PAGES", "Rows that open a page of their own.", "pages" },
};

static struct goat_help_line const goat_help_moving[] =
{
	{ "TABS", "LB and RB, or Q and E, step through the tabs. A click on a tab opens it.", NULL },
	{ "ROWS", "Up and down, the mouse wheel or the pointer choose a row. Left and right change its value.", NULL },
	{ "SCROLLBAR", "Drag the bar at the right, or click along it.", NULL },
	{ "HEADINGS", "Rows are grouped under headings. The focus steps past a heading.", NULL },
	{ "SHOW ALL", "A long group shows its first 8 rows. A on SHOW ALL shows the rest; SHOW FEWER at its end hides them.",
		NULL },
	{ "DIMMED ROWS", "A dimmed row needs another setting on its page first, as the volumes need the sound on, or "
		"something this computer lacks.", NULL },
	{ "GOING BACK", "B or Esc goes back: from a page to its tab, from a tab out of Settings.", NULL },
	{ "KEYBOARD", "The keyboard's own keys.", "keyboard" },
};

static struct goat_help_line const goat_help_keyboard[] =
{
	{ "CTRL+TAB", "Ctrl+Tab and Ctrl+Shift+Tab step through the tabs, as Ctrl+Page Up and Page Down do.", NULL },
	{ "CTRL+1 TO 9", "Ctrl+1 to 9 open a tab by its place. Ctrl+9 opens the last.", NULL },
	{ "TAB", "Tab and Shift+Tab go to the next group of rows or back to the last.", NULL },
	{ "PAGE UP, PAGE DOWN", "A page of rows up or down.", NULL },
	{ "HOME, END", "The first row or the last.", NULL },
	{ "ENTER, ESC", "Enter is A, Esc is B.", NULL },
	{ "F", "Saves the changes, Settings staying up (APPLY).", NULL },
	{ "F1", "Lists the changes waiting.", NULL },
	{ "DELETE", "Lets go of the change to the row chosen (RESET, X).", NULL },
};

static struct goat_help_line const goat_help_changes[] =
{
	{ "CHANGED ROWS", "A changed row has a blue bar at its left, and its tab a dot, until the change is saved.",
		NULL },
	{ "CHANGES WAITING", "The count at the top right. A click on it, F1 or View lists them.", NULL },
	{ "RESET", "X (as it is let go) or Delete lets go of the change to the row chosen.", NULL },
	{ "APPLY", "Y or F saves every change. Settings stays up.", NULL },
	{ "LEAVING", "B with changes waiting asks first: SAVE, DISCARD or CANCEL.", NULL },
	{ "DISPLAY CHANGES", "A saved display change asks KEEP or REVERT. It reverts by itself after 20 seconds.", NULL },
	{ "SAFE GRAPHICS", "After a graphics driver crash, the next session plays with safe graphics, and the start after "
		"it asks KEEP SAFE or RESTORE. SAFE GRAPHICS OFFER on SYSTEM turns it off.", NULL },
	{ "RESTART", "A RESTART badge marks a change the game takes when it restarts.", NULL },
	{ "KEYBOARD", "The keyboard's own keys.", "keyboard" },
};

static struct goat_help_line const goat_help_pins[] =
{
	{ "PIN A ROW", "Click the pin at a row's left, or press R3, to pin it. Its pin fills in.", NULL },
	{ "PINNED TAB", "Pinned rows gather on PINNED, the first tab. It is there only while a row is pinned.", NULL },
	{ "UNPIN", "The same again unpins it. On PINNED the row stays, its pin hollow, until another tab opens.",
		NULL },
	{ "KEPT", "Pins are kept as they change, with your other settings.", NULL },
	{ "CHANGES & SAVING", "How a change is marked, kept and saved.", "changes" },
};

static struct goat_help_line const goat_help_sliders[] =
{
	{ "STEPPING", "Left and right step a slider.", NULL },
	{ "THE BAR", "Drag the bar, or click along it, to set it.", NULL },
	{ "CHOICES", "Left, right or a click on an arrow steps a choice and stops at its ends. A steps on; only on/off goes round.",
		NULL },
	{ "NUMBER CHOICES", "A choice of numbers is a bar: click or drag to a value.", NULL },
	{ "LISTS", "A row marked with three lines opens its values in a list. Choose one with A.", NULL },
	{ "MOVING AROUND", "Tabs, rows and going back.", "moving" },
};

static struct goat_help_line const goat_help_pages[] =
{
	{ "ROWS WITH AN ARROW", "A row ending in an arrow opens a page of its own. B comes back, your changes kept.",
		NULL },
	{ "GROUPS OF ROWS", "Some groups of rows have a page of their own, one row on the tab opening it.", NULL },
	{ "STICK TEST", "Turn a stick round its edge: the circle shows how far its middle is off, and suggests a dead zone past 3%.",
		NULL },
	{ "CHANGES & SAVING", "How a change is marked, kept and saved.", "changes" },
};

#define GOAT_HELP_PAGE(id, title, lines) { id, title, lines, (short)NUMBEROF(lines) }

static struct goat_help_page const goat_help_pages_all[] =
{
	GOAT_HELP_PAGE("topics", "TOPICS", goat_help_topics),
	GOAT_HELP_PAGE("moving", "MOVING AROUND", goat_help_moving),
	GOAT_HELP_PAGE("keyboard", "KEYBOARD", goat_help_keyboard),
	GOAT_HELP_PAGE("changes", "CHANGES & SAVING", goat_help_changes),
	GOAT_HELP_PAGE("pins", "PINS", goat_help_pins),
	GOAT_HELP_PAGE("sliders", "SLIDERS & CHOICES", goat_help_sliders),
	GOAT_HELP_PAGE("pages", "PAGES", goat_help_pages),
};

#undef GOAT_HELP_PAGE

/* where HELP is: the pages opened past TOPICS (goat_help_pages_all's), the
row each was opened from (its line + 1), and the row to choose as the page
shows (its line + 1; 0: its first) */
#define GOAT_HELP_DEPTH 8

struct goat_help_place
{
	short stack[GOAT_HELP_DEPTH];
	short from[GOAT_HELP_DEPTH];
	short depth;
	short jump;
};

/* a page by its id, as links name it (NONE: none) */
static short goat_help_find(char const *id)
{
	short page;

	for (page = 0; id && page < (short)NUMBEROF(goat_help_pages_all); page++)
	{
		if (!strcmp(goat_help_pages_all[page].id, id))
			return page;
	}
	return NONE;
}

/* the page shown: TOPICS, or the last opened past it */
static struct goat_help_page const *goat_help_page_of(struct goat_help_place const *place)
{
	return &goat_help_pages_all[place->depth ? place->stack[place->depth - 1] : 0];
}

/* a line of the page shown (NULL: none) */
static struct goat_help_line const *goat_help_line_of(struct goat_help_place const *place, short line)
{
	struct goat_help_page const *page = goat_help_page_of(place);

	return line >= 0 && line < page->count ? &page->lines[line] : NULL;
}

/* A on a line: its link's page opened, the line kept to come back to
(TRUE: opened) */
static boolean goat_help_open_line(struct goat_help_place *place, short line)
{
	struct goat_help_line const *at = goat_help_line_of(place, line);
	short page = at ? goat_help_find(at->link) : NONE;

	if (page == NONE || place->depth >= GOAT_HELP_DEPTH)
		return FALSE;
	place->from[place->depth] = (short)(line + 1);
	place->stack[place->depth++] = page;
	place->jump = 0;
	return TRUE;
}

/* B on a page past TOPICS: back a page, on the line that opened it (TRUE:
back) */
static boolean goat_help_back_page(struct goat_help_place *place)
{
	if (!place->depth)
		return FALSE;
	place->depth--;
	place->jump = place->from[place->depth];
	return TRUE;
}

/* TOPICS again: another tab, or Settings opening afresh */
static void goat_help_reset(struct goat_help_place *place)
{
	place->depth = 0;
	place->jump = 0;
}
