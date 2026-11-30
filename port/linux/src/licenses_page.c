/*
LICENSES_PAGE.C

Settings' LICENSES (PROFILES > ABOUT > LICENSES ›): GOAT H1's own
license and those of what this build carries, the list in screens/
licenses.xml (each license's name and kind, and in the panel what it is
for), and the chosen one's text in screens/license_text.xml, its lines
scrolled with the d-pad and a page at a time with left and right, as the
NVIDIA DLSS add-on's license is (dlss_addon.c).

The licenses are those the releases carry beside the game (tools/
linux_package.py's notices), each text reflowed to the column by tools/
license_texts.py and embedded (tools/embed_assets.py: licenses_embedded),
each marked with the platforms whose builds carry it, so the list is this
build's: no more and no less.
*/

#include "embedded_assets.h"
#include "licenses_page.h"
#include "../game/menu_table.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LICENSES_NONE (-1)
/* the lines a page is (left and right) */
#define LICENSES_PAGE_LINES 12

/* this build's platform (tools/license_texts.py's) */
#if defined(HALO_WINDOWS)
#define LICENSES_PLATFORM LICENSES_PLATFORM_WINDOWS
#elif defined(HALO_ANDROID)
#define LICENSES_PLATFORM LICENSES_PLATFORM_ANDROID
#elif defined(HALO_IOS) || defined(HALO_MACOS) || defined(__APPLE__)
#define LICENSES_PLATFORM LICENSES_PLATFORM_APPLE
#else
#define LICENSES_PLATFORM LICENSES_PLATFORM_LINUX
#endif

static struct
{
	/* this build's licenses (licenses_embedded's indices), found once */
	int read;
	short count;
	short entries[64];
	/* the list's first row on the table and the chosen license (its row) */
	short first;
	short chosen;
	/* the chosen license's text shown (its row, NONE: none), its bytes,
	each line's start and length, and the text's first line on the table */
	short shown;
	char const *text;
	unsigned int *line_start;
	unsigned short *line_length;
	short line_count;
	short text_first;
} licenses = { 0, 0, { 0 }, 0, 0, LICENSES_NONE, NULL, NULL, NULL, 0, 0 };

static void licenses_read(void)
{
	unsigned int index;

	if (licenses.read)
		return;
	licenses.read = 1;
	for (index = 0; index < licenses_embedded_count &&
		licenses.count < (short)(sizeof(licenses.entries) / sizeof(licenses.entries[0])); index++)
	{
		if (licenses_embedded[index].platforms & LICENSES_PLATFORM)
			licenses.entries[licenses.count++] = (short)index;
	}
}

/* the license of the list's row, or NULL */
static struct license_embedded const *licenses_entry(short row)
{
	licenses_read();
	if (row < 0 || row >= licenses.count)
		return NULL;
	return &licenses_embedded[licenses.entries[row]];
}

/* the row's text made the one shown: its lines found */
static void licenses_show(short row)
{
	struct license_embedded const *entry = licenses_entry(row);
	unsigned int start = 0, at;
	short line = 0;

	free(licenses.line_start);
	free(licenses.line_length);
	licenses.line_start = NULL;
	licenses.line_length = NULL;
	licenses.line_count = 0;
	licenses.text_first = 0;
	licenses.shown = row;
	licenses.text = entry && entry->size ? embedded_assets_data(entry->data_offset, entry->size) : NULL;
	if (!licenses.text || entry->lines == 0 || entry->lines > 32000)
	{
		licenses.text = NULL;
		return;
	}
	licenses.line_start = malloc(sizeof(*licenses.line_start) * entry->lines);
	licenses.line_length = malloc(sizeof(*licenses.line_length) * entry->lines);
	if (!licenses.line_start || !licenses.line_length)
	{
		free(licenses.line_start);
		free(licenses.line_length);
		licenses.line_start = NULL;
		licenses.line_length = NULL;
		licenses.text = NULL;
		return;
	}
	for (at = 0; at <= entry->size && line < (short)entry->lines; at++)
	{
		if (at == entry->size || licenses.text[at] == '\n')
		{
			licenses.line_start[line] = start;
			licenses.line_length[line] = (unsigned short)(at - start);
			line++;
			start = at + 1;
		}
	}
	licenses.line_count = line;
}

int licenses_page_value(const char *name, char *value, unsigned long size)
{
	struct license_embedded const *chosen = licenses_entry(licenses.chosen);
	struct license_embedded const *shown = licenses_entry(licenses.shown);

	value[0] = 0;
	if (!strcmp(name, "licenses.detail"))
		snprintf(value, size, "GOAT H1's license and those of the software and fonts this build carries.");
	else if (!strcmp(name, "licenses.heading") && chosen)
		snprintf(value, size, "%s", chosen->label);
	else if (!strcmp(name, "licenses.kind") && chosen)
		snprintf(value, size, "%s", chosen->kind);
	else if (!strcmp(name, "licenses.about") && chosen)
		snprintf(value, size, "%s", chosen->about);
	else if (!strcmp(name, "licenses.title") && shown)
		snprintf(value, size, "%s", shown->label);
	else if (!strcmp(name, "licenses.empty"))
		snprintf(value, size, "%s", licenses_entry(0) ? "This license's text is missing from the game's files." :
			"No licenses to show.");
	return value[0] != 0;
}

int licenses_page_action(const char *name, short row)
{
	licenses_read();
	if (!strcmp(name, "licenses open"))
	{
		/* (the list's row; a page's row is the text's, never a license's) */
		if (row >= 0 && licenses.first + row < licenses.count)
			licenses.chosen = (short)(licenses.first + row);
		if (!licenses_entry(licenses.chosen))
			return 0;
		licenses_show(licenses.chosen);
		return 1;
	}
	if (!strcmp(name, "licenses page up") || !strcmp(name, "licenses page down"))
	{
		licenses.text_first = (short)(licenses.text_first +
			(!strcmp(name, "licenses page up") ? -LICENSES_PAGE_LINES : LICENSES_PAGE_LINES));
		return 1;
	}
	return 0;
}

/* (the focus kept off the table's ends while there is more past them, the
rows moving instead: dlss_addon.c's) */
static short licenses_scroll(struct menu_table_view *view, short first, short count)
{
	short shown = view->shown, focused = view->focused;

	if (focused >= 0 && focused == shown - 1 && first + shown < count)
	{
		first++;
		view->focus = --focused;
	}
	else if (focused == 0 && first > 0)
	{
		first--;
		view->focus = ++focused;
	}
	if (first > count - shown)
		first = (short)(count - shown);
	if (first < 0)
		first = 0;
	view->count = count;
	view->first = first;
	view->focus_titles = 0;
	return first;
}

static int licenses_heading(short index, unsigned short *words, short size)
{
	(void)index;
	(void)words;
	(void)size;
	return 0;
}

static void licenses_cell_text(struct menu_table_cell *cell, char const *text, int length)
{
	int character;

	if (length > MENU_TABLE_TEXT_LENGTH - 1)
		length = MENU_TABLE_TEXT_LENGTH - 1;
	for (character = 0; character < length && text[character]; character++)
		cell->text[character] = (unsigned char)text[character];
	cell->text[character] = 0;
}

/* ---------- the list: the licenses */

static void licenses_list_update(struct menu_table_view *view)
{
	licenses_read();
	licenses.first = licenses_scroll(view, licenses.first, licenses.count);
	if (view->focused >= 0 && licenses.first + view->focused < licenses.count)
		licenses.chosen = (short)(licenses.first + view->focused);
	view->chosen = licenses.chosen;
}

static void licenses_list_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	struct license_embedded const *entry = licenses_entry(index);

	(void)focused;
	cell->frame = LICENSES_NONE;
	if (!entry)
		return;
	if (!strcmp(column, "license"))
		licenses_cell_text(cell, entry->label, (int)strlen(entry->label));
	else if (!strcmp(column, "kind"))
		licenses_cell_text(cell, entry->kind, (int)strlen(entry->kind));
}

struct menu_table_source const licenses_list_source =
{
	licenses_list_update, licenses_heading, licenses_list_cell, NULL, NULL
};

/* ---------- the text: the shown license's lines */

static void licenses_text_update(struct menu_table_view *view)
{
	licenses.text_first = licenses_scroll(view, licenses.text_first, licenses.text ? licenses.line_count : 0);
	view->chosen = LICENSES_NONE;
}

static void licenses_text_cell(short index, char const *column, int focused, struct menu_table_cell *cell)
{
	(void)focused;
	cell->frame = LICENSES_NONE;
	if (strcmp(column, "line") || !licenses.text || index < 0 || index >= licenses.line_count)
		return;
	licenses_cell_text(cell, licenses.text + licenses.line_start[index], licenses.line_length[index]);
}

static void licenses_text_opened(void)
{
	licenses.text_first = 0;
}

struct menu_table_source const licenses_text_source =
{
	licenses_text_update, licenses_heading, licenses_text_cell, licenses_text_opened, NULL
};
