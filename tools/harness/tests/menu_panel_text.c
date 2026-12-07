/*
MENU_PANEL_TEXT.C (test)

A tall panel's text whole and in its lines: port/linux/src/menu_screens.c's
menu_screen_text (a binding as long as the panel's text, not cut at
MENU_SCREEN_MAXIMUM_TEXT), port/linux/game/menu_functions.c's
settings_text_wrap (a line break in the text a line of its own) and
port/linux/game/menu_screen_tall.inc's tall_text_breaks (a help's '|' a
line break). test_menu_panel_text.py takes the code; a font's width here
is its characters' count.
*/

#include "harness.h"

#include <wchar.h>

#define MENU_SCREEN_MAXIMUM_TEXT 256
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define NUMBEROF(array) (sizeof(array) / sizeof((array)[0]))

typedef int (*menu_screen_value)(void *context, char const *name, char *value, unsigned long size);

static short settings_text_width(long font, wchar_t const *text)
{
	(void)font;
	return (short)wcslen(text);
}

#include "under_test.inc"

static int long_value(void *context, char const *name, char *value, unsigned long size)
{
	/* (as a binding does: no more than its room) */
	unsigned long length = size - 1 < 399 ? size - 1 : 399;

	(void)context;
	if (strcmp(name, "help"))
		return 0;
	memset(value, 'a', length);
	value[length] = 0;
	return 1;
}

int main(int argc, char **argv)
{
	char const *case_name = argc > 1 ? argv[1] : "";

	CASE("long-binding")
	{
		char out[MENU_SCREEN_MAXIMUM_TEXT * 2];

		CHECK(menu_screen_text("{help}", long_value, NULL, out, sizeof(out)), "the binding not filled");
		CHECK(strlen(out) == 399, "a help of 399 characters cut to %u", (unsigned)strlen(out));
		return 0;
	}
	CASE("breaks")
	{
		wchar_t wrapped[128];
		short lines;

		/* (a break kept, the words after it on a line of their own) */
		lines = settings_text_wrap(L"one two\nthree", wrapped, NUMBEROF(wrapped), 0, 40);
		CHECK(lines == 2 && !wcscmp(wrapped, L"one two\r\nthree"), "a break wrapped as %d lines, \"%ls\"", lines,
			wrapped);
		/* (two breaks: a line between) */
		lines = settings_text_wrap(L"a\n\nb", wrapped, NUMBEROF(wrapped), 0, 40);
		CHECK(lines == 3 && !wcscmp(wrapped, L"a\r\n\r\nb"), "two breaks wrapped as %d lines, \"%ls\"", lines,
			wrapped);
		/* (a line too long still wrapped at its words, after a break too) */
		lines = settings_text_wrap(L"aa\nbbb ccc", wrapped, NUMBEROF(wrapped), 0, 5);
		CHECK(lines == 3 && !wcscmp(wrapped, L"aa\r\nbbb\r\nccc"), "wrapped as %d lines, \"%ls\"", lines, wrapped);
		/* (the game's own \r\n one break, not two) */
		lines = settings_text_wrap(L"aa\r\nbbb", wrapped, NUMBEROF(wrapped), 0, 5);
		CHECK(lines == 2 && !wcscmp(wrapped, L"aa\r\nbbb"), "wrapped as %d lines, \"%ls\"", lines, wrapped);
		/* (text with no break as it was) */
		lines = settings_text_wrap(L"bbb ccc", wrapped, NUMBEROF(wrapped), 0, 5);
		CHECK(lines == 2 && !wcscmp(wrapped, L"bbb\r\nccc"), "wrapped as %d lines, \"%ls\"", lines, wrapped);
		return 0;
	}
	CASE("bars")
	{
		unsigned short text[] = { 'd', 'i', 'd', '.', '|', 'C', 0 };

		unsigned short bound[] = { 'a', '|', 'b', 0 };

		tall_text_breaks("did.|C", text);
		CHECK(text[4] == '\n' && text[3] == '.' && text[5] == 'C', "the help's '|' not a line break");
		/* (a binding's words, another player's name, keep their '|') */
		tall_text_breaks("{lobby.card.name}", bound);
		CHECK(bound[1] == '|', "a binding's '|' made a line break");
		return 0;
	}
	return 2;
}
