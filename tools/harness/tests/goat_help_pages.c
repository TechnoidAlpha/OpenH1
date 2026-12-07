/*
GOAT_HELP_PAGES.C (test)

GOAT Settings' HELP pages (goat_help.inc): every link names a page, every
page is reached from TOPICS, A on a line with a link opens its page, B goes
back a page on the line that opened it, the pages opened are bounded, and
another tab starts at TOPICS again. The generated under_test.inc is
goat_help.inc itself.
*/

#include "harness.h"

#include <string.h>

#define TRUE 1
#define FALSE 0
#define NUMBEROF(a) (sizeof(a) / sizeof((a)[0]))

#include "under_test.inc"

#define PAGES ((short)NUMBEROF(goat_help_pages_all))

/* a line of a page by its label (NONE: none) */
static short line_named(char const *page_id, char const *label)
{
	struct goat_help_page const *page = &goat_help_pages_all[goat_help_find(page_id)];
	short line;

	for (line = 0; line < page->count; line++)
	{
		if (!strcmp(page->lines[line].label, label))
			return line;
	}
	return NONE;
}

static void links(void)
{
	boolean reached[64] = {0};
	short queue[64], head = 0, tail = 0, page, line;

	CHECK(!strcmp(goat_help_pages_all[0].id, "topics"), "TOPICS is not the first page");
	CHECK(goat_help_find("topics") == 0 && goat_help_find("pages") == PAGES - 1, "a page is not found by its id");
	CHECK(goat_help_find("nowhere") == NONE && goat_help_find(NULL) == NONE, "a page found for no such id");
	for (page = 0; page < PAGES; page++)
	{
		CHECK(goat_help_pages_all[page].count > 0, "page %s has no rows", goat_help_pages_all[page].id);
		for (line = 0; line < goat_help_pages_all[page].count; line++)
		{
			struct goat_help_line const *at = &goat_help_pages_all[page].lines[line];

			CHECK(at->label[0] && at->text[0], "a row of %s has no words", goat_help_pages_all[page].id);
			CHECK(!at->link || goat_help_find(at->link) != NONE, "%s's %s links to no page (%s)",
				goat_help_pages_all[page].id, at->label, at->link);
		}
	}
	reached[0] = TRUE;
	queue[tail++] = 0;
	while (head < tail)
	{
		page = queue[head++];
		for (line = 0; line < goat_help_pages_all[page].count; line++)
		{
			short to = goat_help_find(goat_help_pages_all[page].lines[line].link);

			if (to != NONE && !reached[to])
			{
				reached[to] = TRUE;
				queue[tail++] = to;
			}
		}
	}
	for (page = 0; page < PAGES; page++)
		CHECK(reached[page], "page %s is not reached from TOPICS", goat_help_pages_all[page].id);
}

static void open_back(void)
{
	struct goat_help_place place = {{0}, {0}, 0, 0};
	short keyboard = line_named("topics", "KEYBOARD");
	short tabs = line_named("moving", "TABS");

	CHECK(!strcmp(goat_help_page_of(&place)->id, "topics"), "HELP does not show TOPICS first");
	place.jump = 3;
	CHECK(goat_help_open_line(&place, keyboard), "A on TOPICS' KEYBOARD opens nothing");
	CHECK(place.depth == 1 && !strcmp(goat_help_page_of(&place)->id, "keyboard"), "KEYBOARD's page is not shown");
	CHECK(place.jump == 0, "a page opened chooses row %d, not its first", place.jump);
	CHECK(goat_help_back_page(&place), "B on KEYBOARD's page is not back a page");
	CHECK(place.depth == 0 && !strcmp(goat_help_page_of(&place)->id, "topics"), "B is not back on TOPICS");
	CHECK(place.jump == keyboard + 1, "back on TOPICS, row %d is chosen, not KEYBOARD's (%d)", place.jump,
		keyboard + 1);
	CHECK(!goat_help_back_page(&place) && place.depth == 0, "B on TOPICS goes back a page (it leaves Settings)");
	CHECK(goat_help_open_line(&place, line_named("topics", "MOVING AROUND")), "MOVING AROUND opens nothing");
	CHECK(!goat_help_open_line(&place, tabs) && place.depth == 1, "A on a row without a link opens a page");
	CHECK(!goat_help_open_line(&place, 99) && !goat_help_open_line(&place, -1) && place.depth == 1,
		"A on no row opens a page");
	CHECK(goat_help_line_of(&place, tabs) && !strcmp(goat_help_line_of(&place, tabs)->label, "TABS"),
		"the shown page's row is not its own");
	CHECK(!goat_help_line_of(&place, goat_help_page_of(&place)->count), "a row past the page's last is shown");
}

static void depth(void)
{
	struct goat_help_place place = {{0}, {0}, 0, 0};
	short index, opened;

	/* (the stack one short of full, PINS on each place: its CHANGES & SAVING
	opens the last place, CHANGES' KEYBOARD then none) */
	CHECK(goat_help_open_line(&place, line_named("topics", "PINS")), "PINS opens nothing");
	for (index = 1; index < GOAT_HELP_DEPTH - 1; index++)
	{
		place.stack[index] = place.stack[0];
		place.from[index] = 1;
	}
	place.depth = GOAT_HELP_DEPTH - 1;
	CHECK(goat_help_open_line(&place, line_named("pins", "CHANGES & SAVING")) && place.depth == GOAT_HELP_DEPTH,
		"the stack's last place takes no page");
	CHECK(!strcmp(goat_help_page_of(&place)->id, "changes"), "CHANGES & SAVING does not show CHANGES");
	CHECK(!goat_help_open_line(&place, line_named("changes", "KEYBOARD")) && place.depth == GOAT_HELP_DEPTH,
		"a page opened past the last the stack holds");
	for (opened = GOAT_HELP_DEPTH; goat_help_back_page(&place); opened--)
		;
	CHECK(opened == 0 && place.depth == 0, "B back to TOPICS took %d too few", opened);
}

static void reset(void)
{
	struct goat_help_place place = {{0}, {0}, 0, 0};

	goat_help_open_line(&place, line_named("topics", "PINS"));
	goat_help_back_page(&place);
	goat_help_open_line(&place, line_named("topics", "PAGES"));
	place.jump = 2;
	goat_help_reset(&place);
	CHECK(place.depth == 0 && place.jump == 0 && !strcmp(goat_help_page_of(&place)->id, "topics"),
		"another tab does not start HELP at TOPICS' first row (depth %d, row %d)", place.depth, place.jump);
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "links"))
		links();
	else if (!strcmp(name, "open-back"))
		open_back();
	else if (!strcmp(name, "depth"))
		depth();
	else if (!strcmp(name, "reset"))
		reset();
	else
		return 2;
	return 0;
}
