/*
MENU_NAV.C

The keyboard's own keys on a list with tabs and headings (menu_nav.h): the
tab a key chooses, the row a key moves the focus to. No menu engine types;
the harness tests it directly (tools/harness/tests/menu_nav.c).
*/

#include "menu_nav.h"

/* (whether the focus takes the row) */
static int menu_nav_focusable(struct menu_nav_row const *rows, int count, int at)
{
	return rows && at >= 0 && at < count && rows[at].kind == MENU_NAV_ROW;
}

int menu_nav_tab_key(int key, int modifiers, int tab, int count)
{
	int digit;

	if (count <= 0 || !(modifiers & MENU_NAV_CTRL) || (modifiers & MENU_NAV_ALT))
		return MENU_NAV_NONE;
	if (tab < 0 || tab >= count)
		tab = 0;
	if (key == MENU_NAV_KEY_TAB)
		return modifiers & MENU_NAV_SHIFT ? (tab ? tab - 1 : count - 1) : (tab + 1) % count;
	if (key == MENU_NAV_KEY_PAGE_UP)
		return tab ? tab - 1 : count - 1;
	if (key == MENU_NAV_KEY_PAGE_DOWN)
		return (tab + 1) % count;
	if (key < MENU_NAV_KEY_DIGIT_1 || key > MENU_NAV_KEY_DIGIT_9)
		return MENU_NAV_NONE;
	digit = key - MENU_NAV_KEY_DIGIT_1 + 1;
	if (digit == 9)
		return count - 1;
	return digit <= count ? digit - 1 : MENU_NAV_NONE;
}

int menu_nav_first(struct menu_nav_row const *rows, int count)
{
	int at;

	for (at = 0; at < count; at++)
	{
		if (menu_nav_focusable(rows, count, at))
			return at;
	}
	return MENU_NAV_NONE;
}

int menu_nav_last(struct menu_nav_row const *rows, int count)
{
	int at;

	for (at = count - 1; at >= 0; at--)
	{
		if (menu_nav_focusable(rows, count, at))
			return at;
	}
	return MENU_NAV_NONE;
}

int menu_nav_step(struct menu_nav_row const *rows, int count, int from, int direction, int wrap)
{
	int at;

	if (direction < 0)
	{
		if (!menu_nav_focusable(rows, count, from))
			return menu_nav_last(rows, count);
		for (at = from - 1; at >= 0; at--)
		{
			if (menu_nav_focusable(rows, count, at))
				return at;
		}
		return wrap ? menu_nav_last(rows, count) : from;
	}
	if (direction > 0)
	{
		if (!menu_nav_focusable(rows, count, from))
			return menu_nav_first(rows, count);
		for (at = from + 1; at < count; at++)
		{
			if (menu_nav_focusable(rows, count, at))
				return at;
		}
		return wrap ? menu_nav_first(rows, count) : from;
	}
	return menu_nav_focusable(rows, count, from) ? from : menu_nav_first(rows, count);
}

int menu_nav_page(struct menu_nav_row const *rows, int count, int from, int direction, int page)
{
	int at, next;

	if (page < 1)
		page = 1;
	at = menu_nav_focusable(rows, count, from) ? from :
		direction < 0 ? menu_nav_last(rows, count) : menu_nav_first(rows, count);
	if (at == MENU_NAV_NONE)
		return MENU_NAV_NONE;
	while (page-- > 0)
	{
		next = menu_nav_step(rows, count, at, direction, 0);
		if (next == at)
			break;
		at = next;
	}
	return at;
}

/* (the first row the focus takes of a row's group, any row of it, a heading
or one not shown too: MENU_NAV_NONE, none) */
static int menu_nav_group_first(struct menu_nav_row const *rows, int count, int at)
{
	int group;

	if (!rows || at < 0 || at >= count)
		return MENU_NAV_NONE;
	group = rows[at].group;
	while (at > 0 && rows[at - 1].group == group)
		at--;
	while (at < count && rows[at].group == group)
	{
		if (menu_nav_focusable(rows, count, at))
			return at;
		at++;
	}
	return MENU_NAV_NONE;
}

/* (the first row the focus takes of the next group on or back with one) */
static int menu_nav_next_group(struct menu_nav_row const *rows, int count, int at, int direction)
{
	int group = rows[at].group;

	if (direction > 0)
	{
		while (at < count && rows[at].group == group)
			at++;
		while (at < count)
		{
			group = rows[at].group;
			if (menu_nav_group_first(rows, count, at) != MENU_NAV_NONE)
				return menu_nav_group_first(rows, count, at);
			while (at < count && rows[at].group == group)
				at++;
		}
	}
	else
	{
		while (at >= 0 && rows[at].group == group)
			at--;
		while (at >= 0)
		{
			group = rows[at].group;
			while (at > 0 && rows[at - 1].group == group)
				at--;
			if (menu_nav_group_first(rows, count, at) != MENU_NAV_NONE)
				return menu_nav_group_first(rows, count, at);
			at--;
		}
	}
	return MENU_NAV_NONE;
}

int menu_nav_group(struct menu_nav_row const *rows, int count, int from, int direction, int wrap)
{
	int at, answer;

	if (!menu_nav_focusable(rows, count, from))
		return direction < 0 ? menu_nav_last(rows, count) : menu_nav_first(rows, count);
	if (direction < 0)
	{
		answer = menu_nav_group_first(rows, count, from);
		if (answer != from)
			return answer;
	}
	answer = menu_nav_next_group(rows, count, from, direction < 0 ? -1 : 1);
	if (answer != MENU_NAV_NONE)
		return answer;
	if (!wrap)
		return from;
	at = direction < 0 ? menu_nav_last(rows, count) : menu_nav_first(rows, count);
	return at == MENU_NAV_NONE ? MENU_NAV_NONE : menu_nav_group_first(rows, count, at);
}
