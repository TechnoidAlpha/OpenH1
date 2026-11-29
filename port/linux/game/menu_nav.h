/*
MENU_NAV.H

The keyboard's own keys on a list with tabs and headings (a screen's
keys="extended", docs/menu_screens.md): which tab a key chooses, and which
row a key moves the focus to. Pure functions of the rows as they are given,
with no menu engine types; tools/harness/tests/menu_nav.c tests them.
*/

#ifndef MENU_NAV_H
#define MENU_NAV_H

/* no row or tab */
#define MENU_NAV_NONE (-1)

/* the keys, as the functions name them: Tab, Page Up, Page Down, the digits
1 to 9, and any other */
#define MENU_NAV_KEY_TAB 1
#define MENU_NAV_KEY_PAGE_UP 2
#define MENU_NAV_KEY_PAGE_DOWN 3
#define MENU_NAV_KEY_DIGIT_1 4
#define MENU_NAV_KEY_DIGIT_9 (MENU_NAV_KEY_DIGIT_1 + 8)
#define MENU_NAV_KEY_OTHER 20

/* the modifiers held with a key, a bit of each */
#define MENU_NAV_CTRL 1
#define MENU_NAV_SHIFT 2
#define MENU_NAV_ALT 4

/* a row's kind: one the focus takes, a heading it passes over (the first
row of a group), or one not shown */
#define MENU_NAV_ROW 1
#define MENU_NAV_HEADING 2
#define MENU_NAV_HIDDEN 3

struct menu_nav_row
{
	int kind;
	/* (the rows of a group have one number, the next group's another) */
	int group;
};

/* the tab a key chooses, of count, tab chosen now: Ctrl+Tab and
Ctrl+Page Down the next, Ctrl+Shift+Tab and Ctrl+Page Up the one before
(both wrapping), Ctrl+1 to Ctrl+8 that one, Ctrl+9 the last; MENU_NAV_NONE
for another key, a key without Ctrl or with Alt, or a digit past the last */
int menu_nav_tab_key(int key, int modifiers, int tab, int count);
/* the first and the last row the focus takes (MENU_NAV_NONE: none) */
int menu_nav_first(struct menu_nav_row const *rows, int count);
int menu_nav_last(struct menu_nav_row const *rows, int count);
/* the row the focus takes next from a row, on (direction 1) or back (-1),
from the far end again past the last while wrap is set, else staying; from
a row it does not take (MENU_NAV_NONE), the first or the last */
int menu_nav_step(struct menu_nav_row const *rows, int count, int from, int direction, int wrap);
/* the row a page of rows on or back, no further than the ends */
int menu_nav_page(struct menu_nav_row const *rows, int count, int from, int direction, int page);
/* the first row the focus takes of the next group with one (on), or of its
own group, else the group before's (back); from a row it does not take, the
first or the last */
int menu_nav_group(struct menu_nav_row const *rows, int count, int from, int direction, int wrap);

#endif
