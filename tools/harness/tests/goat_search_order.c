/*
GOAT_SEARCH_ORDER.C (test)

GOAT Settings' search across its tabs (goat_settings.inc's
goat_search_order): the rows found listed by tab, the tab with the best match
first (equal: the tabs' order), in a tab its section with the best match
first (equal: the tab's order), and in a section the best match first (equal:
the order read). The generated under_test.inc is the structure and the functions.
*/

#include "harness.h"

#include <string.h>

#define GOAT_TAB_COUNT 10

#define GOAT_MAXIMUM_ROWS 224

#include "under_test.inc"

static void place_in(struct goat_found *found, short at, short tab, short section, long score)
{
	found[at].tab = tab;
	found[at].section = section;
	found[at].score = score;
	found[at].order = at;
}

static void place(struct goat_found *found, short at, short tab, long score)
{
	found[at].tab = tab;
	found[at].section = 0;
	found[at].score = score;
	found[at].order = at;
}

/* GRAPHICS' best match (100) over DISPLAY's (90): GRAPHICS' rows first,
best first, then DISPLAY's */
static void best_tab_first(void)
{
	struct goat_found found[4];

	place(found, 0, 1, 90);
	place(found, 1, 2, 40);
	place(found, 2, 2, 100);
	place(found, 3, 1, 25);
	goat_search_order(found, 4);
	CHECK(found[0].order == 2 && found[1].order == 1 && found[2].order == 0 && found[3].order == 3,
		"order %d %d %d %d, not 2 1 0 3", found[0].order, found[1].order, found[2].order, found[3].order);
}

/* tabs of equal best match in the tabs' order; rows of equal score in the
order read */
static void ties(void)
{
	struct goat_found found[5];

	place(found, 0, 3, 50);
	place(found, 1, 1, 50);
	place(found, 2, 3, 50);
	place(found, 3, 1, 50);
	place(found, 4, 3, 20);
	goat_search_order(found, 5);
	CHECK(found[0].order == 1 && found[1].order == 3 && found[2].order == 0 && found[3].order == 2 &&
		found[4].order == 4, "order %d %d %d %d %d, not 1 3 0 2 4", found[0].order, found[1].order, found[2].order,
		found[3].order, found[4].order);
}

/* each tab's rows together, whatever the order read */
static void grouped(void)
{
	struct goat_found found[6];
	short index;

	place(found, 0, 1, 40);
	place(found, 1, 5, 30);
	place(found, 2, 1, 35);
	place(found, 3, 5, 85);
	place(found, 4, 7, 15);
	place(found, 5, 1, 20);
	goat_search_order(found, 6);
	CHECK(found[0].tab == 5 && found[1].tab == 5, "tab 5 (best 85) not first: %d %d", found[0].tab, found[1].tab);
	for (index = 2; index < 5; index++)
		CHECK(found[index].tab == 1, "row %d of tab %d, not 1", index, found[index].tab);
	CHECK(found[5].tab == 7, "tab 7 not last: %d", found[5].tab);
}

/* in a tab, its sections' rows together, the section with the best match
first, then the tab's order */
static void sections(void)
{
	struct goat_found found[5];

	place_in(found, 0, 4, 1, 40);
	place_in(found, 1, 4, 7, 90);
	place_in(found, 2, 4, 1, 60);
	place_in(found, 3, 4, 7, 20);
	place_in(found, 4, 4, 3, 60);
	goat_search_order(found, 5);
	CHECK(found[0].order == 1 && found[1].order == 3 && found[2].order == 2 && found[3].order == 0 &&
		found[4].order == 4, "order %d %d %d %d %d, not 1 3 2 0 4", found[0].order, found[1].order, found[2].order,
		found[3].order, found[4].order);
}

int main(int argc, char **argv)
{
	char const *name = argc > 1 ? argv[1] : "";

	if (!strcmp(name, "best_tab_first"))
		best_tab_first();
	else if (!strcmp(name, "ties"))
		ties();
	else if (!strcmp(name, "grouped"))
		grouped();
	else if (!strcmp(name, "sections"))
		sections();
	else
		return 2;
	return 0;
}
